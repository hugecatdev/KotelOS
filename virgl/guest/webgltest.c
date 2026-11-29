/*
 * Вызовы, которые GL выполняет, а WebGL2 (хост vrend в браузере) отвергает, и что из них выходит в госте.
 * Каждая проверка рисует в маленький кадр и читает результат glReadPixels; сравнивать с
 * LIBGL_ALWAYS_SOFTWARE=1 (softpipe - эталон GL).
 *   webgltest [N]  -> строки "проверка ... OK|ПРИБЛ|FAIL", в конце WEBGLTEST-OK|WEBGLTEST-FAIL
 * ПРИБЛ - не как в GL, но приемлемо (рамку текстуры хост без border clamp заменяет краем).
 * N - ещё N раз завести и удалить поверхность кадра (объекты гостя получают новые номера), потом
 * снова рисовать: номера объектов не должны совпадать со служебной меткой таблицы vrend.
 */
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/glx.h>
#include <X11/Xlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 16

static int fails;

static void report(const char *name, int ok, const char *got)
{
   printf("%-22s %-28s %s\n", name, got, ok == 2 ? "OK" : ok == 1 ? "ПРИБЛ" : "FAIL");
   if (!ok)
      fails++;
}

static GLuint shader(GLenum type, const char *src)
{
   GLuint s = glCreateShader(type);
   GLint ok;
   glShaderSource(s, 1, &src, NULL);
   glCompileShader(s);
   glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
   if (!ok) {
      char log[1024];
      glGetShaderInfoLog(s, sizeof(log), NULL, log);
      printf("шейдер не собрался: %s\n%s\n", log, src);
      exit(1);
   }
   return s;
}

static GLuint program(const char *vs, const char *fs)
{
   GLuint p = glCreateProgram();
   GLint ok;
   glAttachShader(p, shader(GL_VERTEX_SHADER, vs));
   glAttachShader(p, shader(GL_FRAGMENT_SHADER, fs));
   glBindAttribLocation(p, 0, "pos");
   glBindAttribLocation(p, 1, "ia");
   glBindFragDataLocation(p, 0, "o");
   glLinkProgram(p);
   glGetProgramiv(p, GL_LINK_STATUS, &ok);
   if (!ok) {
      char log[1024];
      glGetProgramInfoLog(p, sizeof(log), NULL, log);
      printf("программа не собралась: %s\n", log);
      exit(1);
   }
   glUseProgram(p);
   return p;
}

static const char *VS = "#version 130\nin vec2 pos; void main() { gl_Position = vec4(pos, 0.0, 1.0); }\n";

static void quad(void)
{
   glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

/* кадр W x W с одним цветовым буфером: текстура (tex != 0) или renderbuffer формата fmt */
static GLuint framebuffer(GLenum fmt, GLuint tex)
{
   GLuint fb, rb;
   glGenFramebuffers(1, &fb);
   glBindFramebuffer(GL_FRAMEBUFFER, fb);
   if (tex) {
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
   } else {
      glGenRenderbuffers(1, &rb);
      glBindRenderbuffer(GL_RENDERBUFFER, rb);
      glRenderbufferStorage(GL_RENDERBUFFER, fmt, W, W);
      glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
   }
   if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
      printf("кадр 0x%x неполный\n", fmt);
   glViewport(0, 0, W, W);
   return fb;
}

static GLuint texture(GLenum ifmt, GLenum fmt, GLenum type, int w, int h, const void *data)
{
   GLuint t;
   glGenTextures(1, &t);
   glBindTexture(GL_TEXTURE_2D, t);
   glTexImage2D(GL_TEXTURE_2D, 0, ifmt, w, h, 0, fmt, type, data);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   return t;
}

static void read_rgba(unsigned char *p)
{
   glReadPixels(W / 2, W / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
}

static void clear_red(void)
{
   glClearColor(1, 0, 0, 1);
   glClear(GL_COLOR_BUFFER_BIT);
}

static int is_rgb(const unsigned char *p, int r, int g, int b)
{
   return abs(p[0] - r) < 8 && abs(p[1] - g) < 8 && abs(p[2] - b) < 8;
}

/* текстура 2x1: слева красный, справа синий, выборка левее текстуры (u = -0.25) */
static void wrap_test(const char *name, GLenum wrap)
{
   static const unsigned char texels[] = {255, 0, 0, 255, 0, 0, 255, 255};
   static const float green[] = {0, 1, 0, 1};
   unsigned char p[4];
   char got[64];
   GLuint fb = framebuffer(GL_RGBA8, 0);
   GLuint t = texture(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 2, 1, texels);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
   glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, green);
   program(VS, "#version 130\nuniform sampler2D s; out vec4 o;\n"
               "void main() { o = texture(s, vec2(-0.25, 0.5)); }\n");
   glClearColor(0, 0, 0, 1);
   glClear(GL_COLOR_BUFFER_BIT);
   quad();
   read_rgba(p);
   snprintf(got, sizeof(got), "%d %d %d", p[0], p[1], p[2]);
   /* рамка зелёная, край красный, повтор - синий (заворот на правый тексель) */
   report(name, is_rgb(p, 0, 255, 0) ? 2 : is_rgb(p, 255, 0, 0) ? 1 : 0, got);
   glDeleteTextures(1, &t);
   glDeleteFramebuffers(1, &fb);
}

static void int_tests(void)
{
   static const GLuint clear[] = {10, 20, 30, 40};
   GLuint p[4] = {0};
   char got[64];
   GLuint fb = framebuffer(GL_RGBA8UI, 0);
   glClearBufferuiv(GL_COLOR, 0, clear);
   glReadPixels(W / 2, W / 2, 1, 1, GL_RGBA_INTEGER, GL_UNSIGNED_INT, p);
   snprintf(got, sizeof(got), "%u %u %u %u", p[0], p[1], p[2], p[3]);
   report("очистка RGBA8UI", p[0] == 10 && p[1] == 20 && p[2] == 30 && p[3] == 40 ? 2 : 0, got);

   program(VS, "#version 130\nout uvec4 o; void main() { o = uvec4(5u, 6u, 7u, 8u); }\n");
   quad();
   glReadPixels(W / 2, W / 2, 1, 1, GL_RGBA_INTEGER, GL_UNSIGNED_INT, p);
   snprintf(got, sizeof(got), "%u %u %u %u", p[0], p[1], p[2], p[3]);
   report("запись uvec4", p[0] == 5 && p[1] == 6 && p[2] == 7 && p[3] == 8 ? 2 : 0, got);
   glDeleteFramebuffers(1, &fb);
}

static void int_attrib_test(GLuint vbo)
{
   static const GLint ia[] = {0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255};
   unsigned char p[4];
   char got[64];
   GLuint ib, fb = framebuffer(GL_RGBA8, 0);
   glGenBuffers(1, &ib);
   glBindBuffer(GL_ARRAY_BUFFER, ib);
   glBufferData(GL_ARRAY_BUFFER, sizeof(ia), ia, GL_STATIC_DRAW);
   glVertexAttribIPointer(1, 4, GL_INT, 0, 0);
   glEnableVertexAttribArray(1);
   glBindBuffer(GL_ARRAY_BUFFER, vbo);
   program("#version 130\nin vec2 pos; in ivec4 ia; flat out ivec4 v;\n"
           "void main() { gl_Position = vec4(pos, 0.0, 1.0); v = ia; }\n",
           "#version 130\nflat in ivec4 v; out vec4 o; void main() { o = vec4(v) / 255.0; }\n");
   clear_red();
   quad();
   read_rgba(p);
   snprintf(got, sizeof(got), "%d %d %d", p[0], p[1], p[2]);
   report("атрибут ivec4", is_rgb(p, 0, 255, 0) ? 2 : 0, got);
   glDisableVertexAttribArray(1);
   glDeleteBuffers(1, &ib);
   glDeleteFramebuffers(1, &fb);
}

/* сэмплер в программе есть, но в этом рисовании ничего не даёт (k = 0); на его блоке текстуры - та,
 * в которую рисуем (петля), или целочисленная (не тот тип). GL рисует, WebGL отказывает */
static void unit_tests(void)
{
   static const GLuint itexel[] = {1, 2, 3, 4};
   unsigned char p[4];
   char got[64];
   GLuint target = texture(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, W, W, NULL);
   GLuint fb = framebuffer(GL_RGBA8, target);
   GLuint prog = program(VS, "#version 130\nuniform sampler2D s; uniform float k; out vec4 o;\n"
                             "void main() { o = vec4(0.0, 1.0, 0.0, 1.0) + k * texture(s, vec2(0.5)); }\n");
   glUniform1f(glGetUniformLocation(prog, "k"), 0.0);
   glActiveTexture(GL_TEXTURE0);
   glBindTexture(GL_TEXTURE_2D, target);
   clear_red();
   quad();
   read_rgba(p);
   snprintf(got, sizeof(got), "%d %d %d", p[0], p[1], p[2]);
   report("текстура = цель", is_rgb(p, 0, 255, 0) ? 2 : 0, got);

   GLuint it = texture(GL_RGBA8UI, GL_RGBA_INTEGER, GL_UNSIGNED_INT, 1, 1, itexel);
   glBindTexture(GL_TEXTURE_2D, it);
   clear_red();
   quad();
   read_rgba(p);
   snprintf(got, sizeof(got), "%d %d %d", p[0], p[1], p[2]);
   report("uint под sampler2D", is_rgb(p, 0, 255, 0) ? 2 : 0, got);
   glBindTexture(GL_TEXTURE_2D, 0);
   glDeleteTextures(1, &it);
   glDeleteFramebuffers(1, &fb);
   glDeleteTextures(1, &target);
}

/* SAMPLES_PASSED: в WebGL2 есть только «прошёл ли хоть один сэмпл», vrend умножает его на 1024 - точно
 * только видимость. Важно, что пустое рисование даёт 0, а не прошлый ответ того же запроса */
static void query_test(void)
{
   GLuint q, n[3] = {0};
   char got[64];
   GLuint fb = framebuffer(GL_RGBA8, 0);
   program(VS, "#version 130\nout vec4 o; void main() { o = vec4(1.0); }\n");
   glGenQueries(1, &q);
   glEnable(GL_SCISSOR_TEST);
   for (int k = 0; k < 3; k++) {
      glScissor(0, 0, k == 1 ? 0 : W, k == 1 ? 0 : W);
      glBeginQuery(GL_SAMPLES_PASSED, q);
      quad();
      glEndQuery(GL_SAMPLES_PASSED);
      glGetQueryObjectuiv(q, GL_QUERY_RESULT, &n[k]);
   }
   glDisable(GL_SCISSOR_TEST);
   snprintf(got, sizeof(got), "%u, %u, %u", n[0], n[1], n[2]);
   report("запрос: всё, 0, всё", n[0] == W * W && !n[1] && n[2] == W * W ? 2 : n[0] && !n[1] && n[2] ? 1 : 0, got);
   glDeleteQueries(1, &q);
   glDeleteFramebuffers(1, &fb);
}

/* каждое рисование - со своим смещением полигонов: новое состояние растеризатора, у гостя - новый номер
 * объекта (старые Mesa удаляет из кэша) */
static void many_objects(int n)
{
   unsigned char p[4];
   char got[64];
   GLuint fb = framebuffer(GL_RGBA8, 0);
   program(VS, "#version 130\nout vec4 o; void main() { o = vec4(0.0, 1.0, 0.0, 1.0); }\n");
   glEnable(GL_POLYGON_OFFSET_FILL);
   glEnable(GL_SCISSOR_TEST);
   glScissor(0, 0, 1, 1);
   for (int i = 0; i < n; i++) {
      glPolygonOffset(1.0f + i * 0.25f, 0.0f);
      quad();
      if (i % 4096 == 4095)
         glFinish();
   }
   glDisable(GL_SCISSOR_TEST);
   glDisable(GL_POLYGON_OFFSET_FILL);
   clear_red();
   quad();
   read_rgba(p);
   snprintf(got, sizeof(got), "%d %d %d", p[0], p[1], p[2]);
   report("после N объектов", is_rgb(p, 0, 255, 0) ? 2 : 0, got);
   glDeleteFramebuffers(1, &fb);
}

int main(int argc, char **argv)
{
   static const float pos[] = {-1, -1, 1, -1, -1, 1, 1, 1};
   int attr[] = {GLX_RGBA, GLX_DOUBLEBUFFER, None};
   Display *d = XOpenDisplay(NULL);
   if (!d) {
      printf("нет X\n");
      return 1;
   }
   XVisualInfo *vi = glXChooseVisual(d, DefaultScreen(d), attr);
   XSetWindowAttributes swa = {.colormap = XCreateColormap(d, RootWindow(d, vi->screen), vi->visual, AllocNone)};
   Window w = XCreateWindow(d, RootWindow(d, vi->screen), 0, 0, W, W, 0, vi->depth, InputOutput, vi->visual,
                            CWColormap, &swa);
   GLXContext ctx = glXCreateContext(d, vi, NULL, True);
   glXMakeCurrent(d, w, ctx);
   printf("GL %s, %s\n", glGetString(GL_VERSION), glGetString(GL_RENDERER));

   GLuint vbo;
   glGenBuffers(1, &vbo);
   glBindBuffer(GL_ARRAY_BUFFER, vbo);
   glBufferData(GL_ARRAY_BUFFER, sizeof(pos), pos, GL_STATIC_DRAW);
   glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
   glEnableVertexAttribArray(0);

   wrap_test("CLAMP_TO_BORDER", GL_CLAMP_TO_BORDER);
   wrap_test("CLAMP (старый GL)", GL_CLAMP);
   wrap_test("CLAMP_TO_EDGE", GL_CLAMP_TO_EDGE);
   int_tests();
   int_attrib_test(vbo);
   unit_tests();
   query_test();
   if (argc > 1)
      many_objects(atoi(argv[1]));
   printf("%s\n", fails ? "WEBGLTEST-FAIL" : "WEBGLTEST-OK");
   return fails != 0;
}
