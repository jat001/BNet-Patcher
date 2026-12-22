const CONFIG = /*__BNP_CONFIG__*/ null;

const module = Process.findModuleByName("Agent.exe");
if (!module) throw new Error("Agent.exe module not found");
if (Process.pointerSize !== 4 || CONFIG.architecture !== "x86") {
    throw new Error("Unsupported Agent architecture");
}
const base = module.base;
const address = rva => base.add(rva);
const expectedPrefixes = {
    json_root: [0x6a, 0x20, 0xb8],
    json_overlay: [0x68, 0xb0, 0x00, 0x00, 0x00, 0xb8],
    effective_display: [0x68, 0x98, 0x00, 0x00, 0x00, 0xb8],
};
for (const [name, expected] of Object.entries(expectedPrefixes)) {
    const actual = new Uint8Array(address(CONFIG.functions[name]).readByteArray(expected.length));
    for (let i = 0; i < expected.length; ++i) {
        if (actual[i] !== expected[i]) throw new Error(`Runtime prologue mismatch: ${name}`);
    }
}
const appendExpected = [0x55, 0x8b, 0xec, 0x8b, 0x41, 0x04, 0x3b, 0x41];
const appendActual = new Uint8Array(address(CONFIG.appendRva).readByteArray(appendExpected.length));
for (let i = 0; i < appendExpected.length; ++i) {
    if (appendActual[i] !== appendExpected[i]) throw new Error("Runtime append layout mismatch");
}
const assignExpected = [0x55, 0x8b, 0xec, 0x56, 0x8b, 0xf1, 0x8b, 0x4d, 0x08];
const assignActual = new Uint8Array(address(CONFIG.vectorAssignRva).readByteArray(assignExpected.length));
for (let i = 0; i < assignExpected.length; ++i) {
    if (assignActual[i] !== assignExpected[i]) throw new Error("Runtime vector assignment layout mismatch");
}

const appendLocale = new NativeFunction(address(CONFIG.appendRva), "void",
    ["pointer", "pointer", "pointer"], "thiscall");
const assignVector = new NativeFunction(address(CONFIG.vectorAssignRva), "void",
    ["pointer", "pointer"], "thiscall");
const targets = (CONFIG.products || []).map(item => ({
    uid: item.uid,
    product: item.product.toLowerCase(),
    titan: item.kind === "titan",
}));
const reported = new Set();
const reportedErrors = new Set();
const retained = [];
let titanTemplates = null;
let sharedMask = null;

function readAgentString(object) {
    const size = object.add(16).readU32();
    const capacity = object.add(20).readU32();
    if (size > 128 || capacity > 4096 || capacity < size) return null;
    const data = capacity >= 16 ? object.readPointer() : object;
    if (capacity >= 16 && data.isNull()) return null;
    return data.readCString(size);
}

function readVector(vector) {
    const begin = vector.readPointer();
    const end = vector.add(4).readPointer();
    if (begin.isNull() !== end.isNull()) return null;
    if (begin.isNull()) return [];
    if (end.compare(begin) < 0) return null;
    const bytes = end.sub(begin).toUInt32();
    if (bytes > CONFIG.elementSize * 64 || bytes % CONFIG.elementSize !== 0) return null;
    const result = [];
    for (let offset = 0; offset < bytes; offset += CONFIG.elementSize) {
        const code = readAgentString(begin.add(offset));
        const mask = begin.add(offset + CONFIG.maskOffset).readU32();
        if (code === null || code.length === 0 || mask < 1 || mask > 3) return null;
        result.push({code, mask});
    }
    return result;
}

function sameSet(left, right) {
    if (left.length !== right.length) return false;
    const key = item => `${item.code}:${item.mask}`;
    const a = left.map(key).sort();
    const b = right.map(key).sort();
    return a.every((value, index) => value === b[index]);
}

function describe(values) {
    return values.map(item => ({locale: item.code, mask: item.mask}));
}

function descriptorFor(configuration) {
    const product = readAgentString(configuration);
    if (product === null) return null;
    const normalized = product.toLowerCase();
    return targets.find(target => target.product === normalized) || null;
}

function makeShortString(text) {
    const object = Memory.alloc(24);
    object.writeByteArray(new Array(24).fill(0));
    object.writeUtf8String(text);
    object.add(16).writeU32(text.length);
    object.add(20).writeU32(15);
    retained.push(object);
    return object;
}

function prepareTitanTemplates() {
    if (titanTemplates) return;
    titanTemplates = CONFIG.titanLocales.map(makeShortString);
    sharedMask = Memory.alloc(4);
    sharedMask.writeU32(3);
    retained.push(sharedMask);
}

function appendTitan(vector, index) {
    appendLocale(vector, titanTemplates[index], sharedMask);
}

function patchTitan(vector, allowEmpty) {
    const before = readVector(vector);
    if (before === null) return {error: "invalid_source_vector"};
    const target = CONFIG.titanLocales.map(code => ({code, mask: 3}));
    if (sameSet(before, target)) return {before, after: before, unchanged: true};
    if (before.length === 0 && !allowEmpty) return {before, after: before, unchanged: true};
    prepareTitanTemplates();
    if (before.length === 0) {
        for (let i = 0; i < target.length; ++i) appendTitan(vector, i);
    } else if (before.length === 1 && before[0].code === "zhCN" && before[0].mask === 3) {
        const first = vector.readPointer();
        const capacity = first.add(20).readU32();
        if (capacity < 4) return {error: "invalid_inline_string"};
        const data = capacity >= 16 ? first.readPointer() : first;
        data.writeUtf8String(target[0].code);
        first.add(16).writeU32(target[0].code.length);
        first.add(CONFIG.maskOffset).writeU32(3);
        for (let i = 1; i < target.length; ++i) appendTitan(vector, i);
    } else {
        return {error: "unexpected_titan_source", before};
    }
    const after = readVector(vector);
    if (after === null || !sameSet(after, target)) return {error: "target_validation_failed", before};
    return {before, after, unchanged: false};
}

function restoreProduct(vector, supportedVector, allowEmpty) {
    const before = readVector(vector);
    const supported = readVector(supportedVector);
    if (before === null || supported === null || supported.length === 0) {
        return {error: "invalid_product_vector"};
    }
    if (sameSet(before, supported) || (before.length === 0 && !allowEmpty)) {
        return {before, after: before, unchanged: true};
    }
    if (before.length !== 1 || before[0].code !== "zhCN" || before[0].mask !== 3) {
        return {error: "unexpected_product_display_source", before};
    }
    assignVector(vector, supportedVector);
    const after = readVector(vector);
    if (after === null || !sameSet(after, supported)) return {error: "target_validation_failed", before};
    return {before, after, unchanged: false};
}

function report(target, layer, result) {
    if (result.error) {
        reported.delete(target.uid);
        const key = `${target.uid}:${layer}:${result.error}`;
        if (!reportedErrors.has(key)) {
            reportedErrors.add(key);
            send({kind: "product-error", uid: target.uid, layer, code: result.error});
        }
        return;
    }
    for (const key of reportedErrors) {
        if (key.startsWith(`${target.uid}:`)) reportedErrors.delete(key);
    }
    if (!reported.has(target.uid)) {
        reported.add(target.uid);
        send({kind: "product-protected", uid: target.uid, layer,
            locales: describe(result.after), unchanged: result.unchanged});
    }
}

function applyObjectLayer(parser, target, layer) {
    const configuration = parser.readPointer();
    if (configuration.isNull()) throw new Error("Empty ProductConfiguration");
    const supported = configuration.add(CONFIG.supportedOffset);
    const display = configuration.add(CONFIG.displayOffset);
    const supportedResult = target.titan ? patchTitan(supported, true) : null;
    const displayResult = target.titan ? patchTitan(display, false)
        : restoreProduct(display, supported, false);
    const error = supportedResult && supportedResult.error ? supportedResult.error : displayResult.error;
    report(target, layer, error ? {error} : {
        after: readVector(target.titan && displayResult.after.length ? display : supported),
        unchanged: (supportedResult ? supportedResult.unchanged : true) && displayResult.unchanged,
    });
}

function installObjectHook(rva, layer) {
    Interceptor.attach(address(rva), {
        onEnter() {
            this.parser = this.context.ecx;
            this.target = null;
            try {
                const configuration = this.parser.readPointer();
                if (!configuration.isNull()) this.target = descriptorFor(configuration);
            } catch (_) {}
        },
        onLeave() {
            if (!this.target) {
                try {
                    const configuration = this.parser.readPointer();
                    if (!configuration.isNull()) this.target = descriptorFor(configuration);
                } catch (_) {}
            }
            if (!this.target) return;
            try {
                applyObjectLayer(this.parser, this.target, layer);
            } catch (error) {
                report(this.target, layer, {error: `object_layer_exception:${String(error)}`});
            }
        },
    });
}

installObjectHook(CONFIG.functions.json_root, "root");
installObjectHook(CONFIG.functions.json_overlay, "overlay");

Interceptor.attach(address(CONFIG.functions.effective_display), {
    onEnter(args) {
        this.target = null;
        try {
            this.output = args[0];
            const configuration = this.context.ecx.sub(CONFIG.supportedOffset);
            this.target = descriptorFor(configuration);
            this.supported = configuration.add(CONFIG.supportedOffset);
        } catch (_) {
            this.target = null;
        }
    },
    onLeave() {
        if (!this.target) return;
        try {
            const result = this.target.titan ? patchTitan(this.output, true)
                : restoreProduct(this.output, this.supported, true);
            report(this.target, "effective", result);
        } catch (error) {
            report(this.target, "effective", {error: `effective_layer_exception:${String(error)}`});
        }
    },
});

send({kind: "ready", agentVersion: CONFIG.agentVersion,
    layers: ["root", "overlay", "effective"], targetCount: targets.length});
