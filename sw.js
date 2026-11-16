// Service worker сборки сайта (bundle.py --pwa): страница папки запускается и без сети. Бандл - одна страница
// на десятки МБ; кэш HTTP браузера такую обычно не держит (запись - до 1/8 его размера) и качает её на каждом
// заходе. Здесь копия страницы лежит в Cache Storage, а переход на страницу - запрос к серверу с ETag и
// Last-Modified копии: 304 - открыть копию, 200 - новая сборка (она же - новая копия), нет сети или сбой
// сервера - копия. Копия появляется со второго захода: на первом service worker только ставится, а скачать
// страницу ещё раз ради копии - вдвое больше трафика тем, кто зашёл один раз.
const CACHE = "kt-page";

self.addEventListener("install", (e) => {
  // Chrome сам шлёт переход в сеть, пока service worker просыпается (ServiceWorkerAutoPreload), и обрывает его,
  // когда тот ответил копией - мегабайты впустую на каждом холодном запуске. Явное правило «переходы - в
  // обработчик fetch» (static routing API) это выключает
  if (e.addRoutes) e.waitUntil(e.addRoutes({ condition: { requestMode: "navigate" }, source: "fetch-event" }).catch(() => {}));
  self.skipWaiting();
});
self.addEventListener("activate", (e) => e.waitUntil(self.clients.claim()));

self.addEventListener("fetch", (e) => {
  const req = e.request;
  if (req.mode !== "navigate" || req.method !== "GET") return;
  const url = new URL(req.url), scope = self.registration.scope;
  url.search = "";
  // только сам бандл: остальное в папке (если есть) - мимо, как без service worker
  if (url.href === scope || url.href === scope + "index.html") e.respondWith(page(req, scope));
});

async function page(req, key) {
  const cache = await caches.open(CACHE);
  const old = await cache.match(key);
  const headers = {};
  if (old) {
    const etag = old.headers.get("ETag"), date = old.headers.get("Last-Modified");
    if (etag) headers["If-None-Match"] = etag;
    if (date) headers["If-Modified-Since"] = date;
  }
  // redirect: manual - как у самого перехода: перенаправление браузер пройдёт сам
  const get = () => fetch(req.url, { headers, redirect: "manual", credentials: "same-origin" });
  let res;
  try {
    res = await get();
  } catch (err) {
    if (old) return old;
    throw err;
  }
  if (old && (res.status === 304 || res.status >= 500)) return old;
  if (res.status !== 200 || res.type !== "basic") return res;
  // новая сборка - сначала в копию целиком, потом странице из копии: ответ не раздваивается (res.clone()
  // держал бы в процессе вкладки вторую страницу), а страница всё равно ничего не делает до конца файла -
  // её скрипт после данных бандла
  try {
    await cache.put(key, res);
  } catch (err) {
    // оборвалась загрузка или нет места: прежняя копия, без неё - как без service worker
    return old || get();
  }
  return cache.match(key);
}
