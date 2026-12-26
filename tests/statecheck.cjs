/* node tests/statecheck.cjs [ПАПКА_V86 ...]
 * Для каждой пары сборок сохраняем в одной и восстанавливаем в другой.
 * У последней сборки проверяем также начальную память после распаковки initrd.
 * Нужен Node с zstd в node:zlib. Машина остановлена до загрузки BIOS. */
"use strict";

const assert = require("node:assert/strict");
const { mkdtempSync, rmSync, writeFileSync } = require("node:fs");
const { tmpdir } = require("node:os");
const { zstdCompressSync } = require("node:zlib");
const path = require("node:path");

const PAGE = 4096;
const SIZE = 16 * 1024 * 1024;
const engines = process.argv.slice(2);
if (!engines.length) engines.push("vendor/v86");

async function machine(dir, initrd) {
    const { V86 } = require(path.resolve(dir, "libv86.js"));
    const vm = new V86({
        wasm_path: path.resolve(dir, "v86.wasm"),
        memory_size: initrd ? 2 * SIZE : SIZE,
        initrd,
        autostart: false,
        log_level: 0,
    });
    await new Promise(resolve => vm.add_listener("emulator-loaded", resolve));
    return vm;
}

async function coldStart(dir) {
    // Указываем только initrd. v86 распакует архив до выделения RAM.
    // Без ядра и BIOS в адресное пространство гостя ничего не загружается.
    const tmp = mkdtempSync(path.join(tmpdir(), "v86-initrd-"));
    let vm;
    try {
        const url = path.join(tmp, "initrd.zst");
        const size = 5 * 1024 * 1024;
        writeFileSync(url, zstdCompressSync(Buffer.alloc(size, 0x6a)));
        vm = await machine(dir, { url, size });
        const ram = vm.read_memory(0, 2 * SIZE);
        assert.equal(ram.length, 2 * SIZE);
        assert.equal(ram.findIndex(byte => byte !== 0), -1, "initial RAM");
    } finally {
        if (vm) await vm.destroy();
        rmSync(tmp, { recursive: true, force: true });
    }
}

function pattern(name) {
    const data = Buffer.alloc(SIZE);
    if (name === "mixed") {
        // Одиночные биты на всех позициях внутри блока, целая серия больше
        // одного МиБ и байт в самом конце последней страницы.
        for (let i = 0; i < 128; i++) data[i * PAGE + (i < 64 ? i : PAGE - i)] = 1 << (i % 8);
        for (let i = 0; i < 100; i++) data[(i * 3 + 300) * PAGE + 4095] = i + 1;
        for (let i = SIZE / 2; i < SIZE * 3 / 4; i++) data[i] = (i ^ (i >>> 12)) & 255;
        data[SIZE - 1] = 0xee;
    }
    else if (name === "full") data.fill(0x5a);
    return data;
}

async function check(from, to) {
    for (const name of ["mixed", "empty", "full"]) {
        const expected = pattern(name);
        from.write_memory(expected, 0);
        const state = await from.save_state();
        const raw = Buffer.from(state);
        assert.equal(raw.readUInt32LE(4), 6);
        const info = JSON.parse(raw.toString("utf8", 16, 16 + raw.readUInt32LE(12)));
        const ram = info.buffer_infos[info.state[77].buffer_id];
        assert.equal(ram.length, name === "mixed" ? (128 + 100 + 1024 + 1) * PAGE : name === "empty" ? 0 : SIZE);
        const compressed = zstdCompressSync(raw);
        for (const image of [state, Uint8Array.from(compressed).buffer]) {
            to.write_memory(Buffer.alloc(SIZE, 0xa5), 0);
            await to.restore_state(image);
            assert.equal(Buffer.compare(expected, to.read_memory(0, SIZE)), 0, name + " RAM");
        }
    }
}

async function main() {
    await coldStart(engines.at(-1));
    console.log(engines.at(-1), "initial RAM OK");
    const machines = new Map();
    try {
        for (const dir of engines) machines.set(dir, await machine(dir));
        for (const [source, from] of machines) {
            for (const [target, to] of machines) {
                await check(from, to);
                console.log(source, "->", target, "OK");
            }
        }
    } finally {
        for (const vm of machines.values()) await vm.destroy();
    }
}

main().catch(error => {
    console.error(error);
    process.exitCode = 1;
});
