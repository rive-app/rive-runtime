@ffi("test.conformance")
export declare namespace conformance {
    export enum Mode {
        Fast = 1,
        Accurate = 2,
    }

    export struct Point {
        x: f64;
        y: f32;
        tag: u16;
        flag: bool;
        mode: Mode;
    }

    export resource Store {
        static open(name: string): Store?;
        getNumber(key: string, fallback: f64): f64;
        setNumber(key: string, value: f64): bool;
        getText(key: string): string?;
        setText(key: string, value: string): bool;
        read(key: string): Uint8Array?;
        write(key: string, data: Uint8Array): bool;
        sumF32(values: Float32Array): f64;
        sumStatic(values: StaticArray<i32>): i32;
        transformPoint(pt: Point): Point;
        sync(): Promise<bool>;
        loadText(key: string): Promise<string?>;
        loadBytes(key: string): Promise<Uint8Array?>;
        failAsync(msg: string): Promise<i32>;
        tryReenter(): i32;
        release(): void;
    }

    export resource Token {
        static create(id: u32): Token;
        value(): u32;
        release(): void;
    }

    function add(a: i32, b: i32): i32;
    function crc32(bytes: Uint8Array): u32;
    function sumBuffer(buf: ArrayBuffer): u32;
    function repeatText(unit: string, count: u32): string;
    function asyncHash(bytes: Uint8Array): Promise<u32>;
    function asyncEcho(text: string): Promise<string>;
}
