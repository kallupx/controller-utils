"use strict";
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");
const filterSource =
    fs.readFileSync(path.join(__dirname, "../src/steamvr/input_filter.js"), "utf8");
const filterScript = new vm.Script(`globalThis.filter = ${filterSource}`);
// A private snapshot of a Steam build can supply its two method sources to run the same suite.
const fixtureDirectory = process.env.CONTROLLER_UTILS_STEAM_INPUT_FIXTURES;
const dispatchSource = fixtureDirectory
                           ? fs.readFileSync(path.join(fixtureDirectory, "menu.js"), "utf8")
                           : require("./fixtures/steam_input_dispatch.json");
const systemSource = fixtureDirectory
                         ? fs.readFileSync(path.join(fixtureDirectory, "system.js"), "utf8")
                         : require("./fixtures/steam_system_input.json");
const serial = "TEST000000001", owner = "test-123";

function harness({menu = dispatchSource, system = systemSource} = {}) {
    let time = 0, id = 0, keyboardInput, keyboardComponent;
    const timers = new Map(), delivered = [], sources = [], systemSourceTypes = [];
    const keyboard = [], keyboardModes = [], windowStreams = [];
    const controllers = [ {
        nControllerIndex : 2,
        strSerialNumber : serial,
        eControllerType : 10,
        bBluetooth : true,
        bRemoteDevice : false
    } ];
    const trace = () => {};
    const sourceTypes = {KEYBOARD_SIMULATOR : 3, GAMEPAD : 1};
    const dispatch = (_target, type, event) => delivered.push({type, ...event});
    const keyboardClient = Show => ({OpenVR : {Keyboard : {Show}}});
    const context = vm.createContext({
        performance : {now : () => time},
        setTimeout : (fn, delay) => {
            timers.set(++id, {fn, at : time + delay});
            return id;
        },
        clearTimeout : token => timers.delete(token),
        ControllerStore : {GetControllers : () => controllers},
        SteamClient : {
            ...keyboardClient(() => assert.fail("Shared context has no overlay")),
            Input : {SetKeyboardActionset : (...args) => keyboardModes.push(args)}
        },
        g_PopupManager : {
            GetPopupForVROverlayKey(key) {
                if (key !== "valve.steam.gamepadui.keyboard") {
                    assert.equal(key, "valve.steam.gamepadui.main");
                    return {window : {SteamClient : keyboardClient(() => keyboard.push("show"))}};
                }
                const stream = enabled => windowStreams.push(enabled);
                const nodes = () => [{__reactFiber$test : {stateNode : keyboardComponent}}];
                return keyboardInput && {
                    window : {
                        SteamClient : {Input : {EnableControllerAnalogInputMessages : stream}},
                        document : {hidden : false, querySelectorAll : nodes}
                    }
                };
            }
        },
        he : trace,
        oe : assert,
        n: {pR: {}},
        e: {Vz: sourceTypes},
        w: {AE: dispatch},
        Uh: trace,
        $Pe: assert,
        eFe: assert,
        G: {},
        Ac: sourceTypes,
        jc: sourceTypes,
        hc: dispatch,
        gc: dispatch,
        sourceTypeChanged: type => systemSourceTypes.push(type),
        sourceChanged : (...args) => sources.push(args)
    });
    vm.runInContext(`
        globalThis.originalDispatch = ({${menu}}).OnButtonActionInternal;
        globalThis.FocusNavController = Object.assign(Object.create({OnButtonActionInternal: originalDispatch}), {
            m_rgCatchAllGamepadInput: [],
            m_rgGamepadInputSources: [Object.assign(Object.create({${system}}), {
                HandleControllerInputMessages() {}, HandleSystemKeyEvents() {},
                SetSourceType(type) { sourceTypeChanged(type); },
                OnButtonDown(button,index) { FocusNavController.OnButtonActionInternal(true,button,1,index,false); },
                OnButtonUp(button,index) { FocusNavController.OnButtonActionInternal(false,button,1,index,false); },
                m_rgControllers: new Map([[2, {activeButtons: {}}]])})],
            GetEventTarget() { return [{}, null]; },
            ChangeNavigationSource(...args) { sourceChanged(...args); },
            SetSystemKeyAppIDHint(value) { this.m_nSystemKeyAppIDHint=value; },
            BatchedUpdate(fn) { return fn(); }
        });
    `,
                    context);
    filterScript.runInContext(context);
    const nav = context.FocusNavController;
    const source = nav.m_rgGamepadInputSources[0],
          activeButtons = source.m_rgControllers.get(2).activeButtons;
    source.m_NavController = nav;
    const renew = (enabled = true, changed = {}) =>
        context.filter({serial, owner, enabled, ...changed});
    const typing = (touches = 3) => renew(false, {typing : true, touches, held : false});
    const stopTyping = (held = false) => renew(true, {typing : false, touches : 0, held});
    const typeFor = (cycles, touches, readAnalog = () => {}) => {
        for (let i = 0; i < cycles; ++i) {
            typing(touches);
            readAnalog();
            advance(200);
        }
    };
    const button = (down, code, sourceType = 1, index = 2) => {
        // The real physical source updates this before calling the wrapped dispatch.
        const state = source.m_rgControllers.get(index);
        if (state)
            state.activeButtons[code] = down;
        return nav.OnButtonActionInternal(down, code, sourceType, index, false);
    };
    const advance = milliseconds => {
        time += milliseconds;
        for (const [key, timer] of [...timers]) {
            if (timer.at <= time && timers.has(key)) {
                timers.delete(key);
                timer.fn();
            }
        }
    };
    const mountKeyboard = () => {
        keyboardInput = vm.runInContext(`(() => {
            class Dispatcher {
                calls = [];
                listeners = new Set();
                Dispatch(...args) {
                    this.calls.push(args);
                    for (const fn of this.listeners) fn(...args);
                }
            }
            return new (class {
                analogRequests = [];
                EnableAnalogInputMessages(enabled) { this.analogRequests.push(enabled); }
                m_rgControllers = new Map([[2, {activeButtons: {}, controllerType: 10, controllerStyle: 0}]]);
                m_ButtonDownCallbacks = new Dispatcher();
                m_ButtonUpCallbacks = new Dispatcher();
                m_AnalogCallbacks = new Dispatcher();
                RegisterForAnalog(fn) {
                    const {listeners} = this.m_AnalogCallbacks;
                    listeners.add(fn);
                    return {Unregister: () => listeners.delete(fn)};
                }
            })();
        })()`,
                                        context);
        const target = {BIsElementValidForInput : () => true};
        const manager = {
            m_currentVirtualKeyboardRef : target,
            m_ActiveElementProps : {},
            m_bIsVirtualKeyboardModal : {Value : false},
            SetVirtualKeyboardHidden() {
                keyboard.push('hide');
                this.m_lastActiveVirtualKeyboardRef = this.m_currentVirtualKeyboardRef;
                this.m_currentVirtualKeyboardRef = null;
            },
            ShowVirtualKeyboard(ref, props, modal) {
                assert.equal(ref, target);
                assert.equal(modal, false);
                keyboard.push('reopen');
                this.m_currentVirtualKeyboardRef = ref;
            }
        };
        keyboardComponent = {
            m_trackpadInput : keyboardInput,
            props : {
                VirtualKeyboardManager : manager,
                windowInstance :
                    {IsStandaloneKeyboardWindow : () => false, IsDesktopOverlayWindow : () => false}
            }
        };
        return keyboardInput;
    };
    return {
        context,
        nav,
        source,
        controllers,
        delivered,
        sources,
        systemSourceTypes,
        keyboard,
        keyboardModes,
        windowStreams,
        renew,
        typing,
        stopTyping,
        typeFor,
        button,
        advance,
        mountKeyboard,
        activeButtons,
        menuPatched : () => Object.hasOwn(nav, 'OnButtonActionInternal'),
        systemPatched : () => Object.hasOwn(source, 'OnSystemButtonPress'),
        system : (enabled = true, tap = 0, changed = {}) =>
            renew(enabled, {systemOnly : true, tap, ...changed}),
        keyboardAction : changed => renew(false, {keyboard : true, actionOnly : true, ...changed}),
        get manager() {
            return keyboardComponent.props.VirtualKeyboardManager;
        }
    };
}

function focusOverlay(context, steam, key) {
    context.vrGamepadInput = {
        FocusedVROverlayOwnedBySteam : steam,
        m_lastOverlayInputFocusChangedMessage : {overlay_key : () => key}
    };
}

function test(name, fn) {
    try {
        fn();
    } catch (error) {
        throw new Error(name, {cause : error});
    }
}

test("menu and system reject incompatible dispatchers independently", () => {
    const cases = [
        [
            'menu', dispatchSource, /^([^(]*\()([^,]+),([^,]+),([^,]+),/, "$1$2,$4,$3,",
            /Unsupported Steam input dispatcher version/
        ],
        [
            'menu', dispatchSource, "vgp_onbuttondown", "vgp_onactiondown",
            /Unsupported Steam input dispatcher version/
        ],
        [
            'system', systemSource, /^([^(]*\()([^,]+),([^)]+)\)/, "$1$3,$2)",
            /Unsupported Steam system button dispatcher/
        ],
        [
            'system', systemSource, "KEYBOARD_SIMULATOR", "KEYBOARD_simulator",
            /Unsupported Steam system button dispatcher/
        ]
    ];
    for (const [lease, source, before, after, error] of cases) {
        const unknown = source.replace(before, after);
        assert.notEqual(unknown, source);

        const h = harness({[lease] : unknown});
        const [acquire, patched, other] = lease === 'menu' ? [ h.renew, h.menuPatched, h.system ]
                                                           : [ h.system, h.systemPatched, h.renew ];
        assert.throws(() => acquire(), error);
        assert.equal(patched(), false);
        assert.equal(other().active, true);
    }
});

test("rebundled dispatchers with renamed minified identifiers still work", () => {
    const rebundledMenu =
        "OnButtonActionInternal($a,$b,$c,$d,i,a,o,s,c,l){for(let x=this.m_rgCatchAllGamepadInput.length-1;x>=0;x--)if(this.m_rgCatchAllGamepadInput[x]($b,$a,i??!1))return;eFe(!!a==!!o,`mismatch`);let u=a,d=o;(u==null||d==null)&&([u,d]=this.GetEventTarget($b,$c,$a)),d?.BIsGamepadInputSuppressed()&&!s?Uh(`suppressed`):(this.ChangeNavigationSource($c,$d,c,l),this.BatchedUpdate(()=>gc(u,$a?`vgp_onbuttondown`:`vgp_onbuttonup`,{button:$b,source:$c,is_repeat:i})))}";
    const rebundledSystem =
        "OnSystemButtonPress($b,$i){let n=$i===void 0;n&&this.SetSourceType(jc.KEYBOARD_SIMULATOR);try{this.OnButtonDown($b,$i),this.OnButtonUp($b,$i)}finally{n&&this.SetSourceType(jc.GAMEPAD)}}";
    const h = harness({menu : rebundledMenu, system : rebundledSystem});
    assert.equal(h.renew().active, true);
    assert.equal(h.system().active, true);
    h.button(true, 1);
    assert.equal(h.delivered.length, 0);
    h.source.OnSystemButtonPress(27, 2);
    assert.equal(h.delivered.length, 0);
    h.system(true, 1);
    assert.deepEqual(h.delivered.map(event => event.type),
                     [ "vgp_onbuttondown", "vgp_onbuttonup" ]);
});

test("simulated system button passes through", () => {
    const h = harness(), {source} = h;
    assert.equal(h.system().active, true);
    source.OnSystemButtonPress(27); // Steam's keyboard-simulated button still passes through.
    assert.deepEqual(h.delivered.map(event => event.type),
                     [ "vgp_onbuttondown", "vgp_onbuttonup" ]);
    assert.deepEqual(h.systemSourceTypes, [ 3, 1 ]);
});

test("physical system lease, tap replay, owner and expiry", () => {
    const h = harness(), {source} = h;
    const system = (enabled = true, tap = 0, changed = {}) =>
        h.system(enabled, tap, {owner : 'system-owner', ...changed});
    assert.equal(system().active, true);
    source.OnSystemButtonPress(27, 2);
    assert.equal(h.delivered.length, 0);
    source.OnSystemButtonPress(28, 2);
    source.OnSystemButtonPress(27, 3);
    assert.equal(h.delivered.length, 4);
    h.delivered.length = 0;
    h.renew();
    system(true, 1);
    assert.deepEqual(h.delivered.map(e => e.type), [ 'vgp_onbuttondown', 'vgp_onbuttonup' ]);
    system(true, 1);
    assert.equal(h.delivered.length, 2);
    assert.throws(() => system(true, 1, {owner : 'other'}), /Another/);
    h.advance(1000);
    assert.equal(h.systemPatched(), false);
    system(true, 1);
    assert.equal(h.delivered.length, 2);
    system(true, 2);
    assert.equal(h.delivered.length, 4);
    system(false, 2);
    assert.equal(h.systemPatched(), false);
    assert.equal(h.menuPatched(), false);
    source.OnSystemButtonPress(27, 2);
    assert.equal(h.delivered.length, 6);
});

test("system releases on serial change", () => {
    const h = harness(), {source} = h;
    h.system();
    h.controllers[0].strSerialNumber = 'OTHER';
    source.OnSystemButtonPress(27, 2);
    assert.equal(h.delivered.length, 2);
    assert.equal(h.systemPatched(), false);
});

test("system prototype replacement is rejected", () => {
    const h = harness(), {source} = h;
    Object.getPrototypeOf(source).OnSystemButtonPress = function changed() {};
    assert.throws(() => h.system(), /Unsupported/);
});

test("malformed system leases are rejected", () => {
    const h = harness();
    for (const fields of [{systemOnly : 'true'}, {systemOnly : true, tap : -1},
                          {systemOnly : true, tap : 0x100000000}, {systemOnly : true, tap : true},
                          {systemOnly : true, keyboard : true, tap : 0}, {tap : 1}])
        assert.throws(() => h.renew(true, fields), /Invalid/);
});

test("live analog replies keep the keyboard healthy", () => {
    const h = harness(), input = h.mountKeyboard();
    h.renew();
    assert.equal(h.typing().keyboardWatch, true);
    assert.equal(Object.hasOwn(input.m_AnalogCallbacks, 'Dispatch'), false);
    assert.equal(h.menuPatched(), false);
    for (let i = 0; i < 15; ++i) {
        input.m_AnalogCallbacks.Dispatch(19, 2, .3, .4);
        input.m_AnalogCallbacks.Dispatch(21, 2, -.3, -.4);
        h.advance(200);
        h.typing();
    }
    assert.equal(h.keyboardModes.length, 1);
    h.stopTyping();
    h.advance(100);
    assert.deepEqual(h.keyboard, []);
    assert.equal(input.m_AnalogCallbacks.listeners.size, 0);
});

test("silent keyboard requests stream recovery", () => {
    const h = harness(), input = h.mountKeyboard();
    h.renew();
    h.typing();
    for (let i = 0; i < 10; ++i) {
        h.advance(200);
        h.typing();
    }
    assert.equal(h.keyboardModes.length, 2);
    assert.deepEqual(h.windowStreams, [ true, true ]);
    assert.deepEqual(h.keyboard, []);
    h.typing(0);
    h.advance(200);
    h.typing(0);
    assert.deepEqual(h.keyboard, []);
    h.stopTyping(true);
    assert.deepEqual(h.keyboard, []);
    assert.equal(input.m_AnalogCallbacks.listeners.size, 0);
});

test("release after recovery reopens the same keyboard", () => {
    const h = harness(), input = h.mountKeyboard();
    h.renew();
    h.typeFor(10, 1);
    h.stopTyping();
    assert.deepEqual(h.keyboard, [ 'hide' ]);
    h.advance(80);
    assert.deepEqual(h.keyboard, [ 'hide', 'reopen' ]);
    h.advance(2000);
    assert.deepEqual(h.keyboard, [ 'hide', 'reopen' ]);
    assert.equal(input.m_AnalogCallbacks.listeners.size, 0);
});

test("keyboard action leaves the watch to expire", () => {
    const h = harness(), input = h.mountKeyboard();
    h.typing(2);
    const watch = h.context.__controllerutilsKeyboardWatchV1;
    h.keyboardAction({serial : 'keyboard-shortcut', owner : 'shortcut'});
    assert.equal(h.context.__controllerutilsKeyboardWatchV1, watch);
    assert.deepEqual(h.keyboard, [ 'show' ]);
    h.keyboard.length = 0;
    h.advance(1001);
    assert.equal(input.m_AnalogCallbacks.listeners.size, 0);
    assert.equal(h.context.__controllerutilsKeyboardWatchV1, undefined);
    assert.deepEqual(h.keyboard, []);
    for (const changed
             of [{typing : 1}, {typing : true}, {touches : 4}, {touches : .5}, {held : 1}])
        assert.throws(() => h.renew(true, changed), /Invalid/);
});

test("switching keyboard inputs retires the old listener", () => {
    const h = harness(), first = h.mountKeyboard();
    h.typing(2);
    const second = h.mountKeyboard();
    h.typing(2);
    assert.equal(first.m_AnalogCallbacks.listeners.size, 0);
    assert.equal(second.m_AnalogCallbacks.listeners.size, 1);
    h.controllers.splice(0);
    h.typing(2);
    assert.equal(second.m_AnalogCallbacks.listeners.size, 0);
    assert.deepEqual(h.keyboard, []);
});

test("different keyboard ref cancels reopen", () => {
    const h = harness(), input = h.mountKeyboard();
    h.typeFor(10, 3, () => {
        input.m_AnalogCallbacks.Dispatch(19, 2, .2, .4);
        input.m_AnalogCallbacks.Dispatch(21, 7, .2, .4);
    });
    h.stopTyping();
    h.manager.m_currentVirtualKeyboardRef = {};
    h.advance(80);
    assert.deepEqual(h.keyboard, [ 'hide' ]);
});

test("missing manager action prevents reopening", () => {
    const h = harness();
    h.mountKeyboard();
    delete h.manager.ShowVirtualKeyboard;
    h.typeFor(10, 1);
    h.stopTyping();
    h.advance(80);
    assert.deepEqual(h.keyboard, []);
});

test("keyboard action leaves menu lease owned and expiring", () => {
    const h = harness();
    h.renew();
    const lease = h.context.__controllerutilsInputFilterV1;
    h.advance(500);
    assert.equal(
        h.keyboardAction({serial : 'keyboard-shortcut', owner : 'separate-process'}).active, false);
    assert.deepEqual(h.keyboard, [ 'show' ]);
    assert.equal(h.context.__controllerutilsInputFilterV1, lease);
    h.button(true, 1);
    h.button(false, 1);
    assert.equal(h.delivered.length, 0);
    h.advance(501);
    assert.equal(h.menuPatched(), false);
    for (const changed of [{actionOnly : 1}, {actionOnly : true},
                           {actionOnly : true, keyboard : true, enabled : true}])
        assert.throws(() => h.renew(false, changed), /Invalid/);
});

test("keyboard action works without input stores", () => {
    const h = harness();
    delete h.context.ControllerStore;
    delete h.context.FocusNavController;
    assert.equal(h.keyboardAction().active, false);
    assert.deepEqual(h.keyboard, [ 'show' ]);
});

test("focused Steam window opens its own keyboard", () => {
    const h = harness();
    h.nav.m_ActiveContext = {
        m_activeWindow :
            {SteamClient : {OpenVR : {Keyboard : {Show : () => h.keyboard.push("focused")}}}}
    };
    assert.equal(h.renew(true, {keyboard : true}).active, true);
    assert.deepEqual(h.keyboard, [ "focused" ]);
    h.renew(false);
});

test("Steam overlay routes to Steam keyboard", () => {
    const h = harness();
    focusOverlay(h.context, true, 'valve.steam.gamepadui.main');
    const result = h.keyboardAction();
    assert.equal(result.keyboardOverlay, undefined);
    assert.deepEqual(h.keyboard, [ 'show' ]);
});

test("foreign overlay returns its target without opening Steam keyboard", () => {
    const h = harness();
    h.renew();
    const lease = h.context.__controllerutilsInputFilterV1;
    const target = 'gamescope.gamescope-0.window.62';
    focusOverlay(h.context, false, target);
    const result = h.keyboardAction({serial : 'keyboard-shortcut', owner : 'shortcut'});
    assert.equal(result.keyboardOverlay, target);
    assert.equal(result.active, false);
    assert.deepEqual(h.keyboard, []);
    assert.equal(h.context.__controllerutilsInputFilterV1, lease);
    h.renew(false);
});

test("foreign overlay keys are validated", () => {
    for (const target of ['', 'x'.repeat(256), 'window\n', 'window\0', null]) {
        const h = harness();
        focusOverlay(h.context, false, target);
        assert.throws(() => h.keyboardAction(), /Focused window keyboard is unavailable/);
        assert.deepEqual(h.keyboard, []);
    }
});

test("menu lease suppresses and restores physical analog input", () => {
    const h = harness(), input = h.mountKeyboard();
    const down = input.m_ButtonDownCallbacks, up = input.m_ButtonUpCallbacks,
          analog = input.m_AnalogCallbacks;
    const original = down.Dispatch;
    assert.equal(h.renew().active, true);
    assert.equal(up.calls.length, 2);
    input.m_rgControllers.get(2).activeButtons[19] = true;
    input.m_rgControllers.get(2).activeButtons[21] = true;
    for (const button of [19, 21, 8])
        down.Dispatch(button, 1, 2, false);
    for (const [pad, x] of [[ 19, 120 ], [ 21, 300 ]])
        analog.Dispatch(pad, 2, x, 80);
    assert.equal(down.calls.length, 0);
    assert.equal(analog.calls.length, 0);
    down.Dispatch(19, 1, 7, false);
    analog.Dispatch(19, 7, 50, 60);
    assert.equal(down.calls.length, 1);
    assert.equal(analog.calls.length, 1);
    assert.equal(h.renew(false).active, false);
    assert.deepEqual(Array.from(input.analogRequests), [ true ]);
    assert.equal(down.Dispatch, original);
    assert.deepEqual([...down.calls.slice(1) ].map(args => args[0]), [ 19, 21 ]);
    assert.deepEqual([...analog.calls.slice(1) ].map(args => Array.from(args)),
                     [ [ 19, 2, 120, 80 ], [ 21, 2, 300, 80 ] ]);
    assert.equal(input.m_rgControllers.get(2).activeButtons[19], true);
    assert.equal(input.m_rgControllers.get(2).activeButtons[21], true);
    input.m_rgControllers.get(2).activeButtons[19] = false;
    input.m_rgControllers.get(2).activeButtons[21] = false;
    assert.equal(h.renew().active, true);
    down.Dispatch(19, 1, 2, false);
    analog.Dispatch(19, 2, 140, 90);
    assert.equal(down.calls.length, 3);
    assert.equal(analog.calls.length, 3);
    h.advance(1001);
    assert.equal(down.Dispatch, original);
    assert.equal(h.renew().active, true);
    h.controllers[0].strSerialNumber = "OTHER00000001";
    analog.Dispatch(19, 2, 160, 95);
    assert.equal(down.Dispatch, original);
    assert.equal(analog.calls.length, 4);
    assert.equal(h.menuPatched(), false);
});

test("keyboard replacement restores patched dispatchers", () => {
    const h = harness();
    h.renew();
    const first = h.mountKeyboard(), original = first.m_AnalogCallbacks.Dispatch;
    h.renew();
    assert.notEqual(first.m_AnalogCallbacks.Dispatch, original);
    const second = h.mountKeyboard();
    h.renew();
    assert.equal(first.m_AnalogCallbacks.Dispatch, original);
    assert.deepEqual(Array.from(first.analogRequests), []);
    assert.equal(Object.hasOwn(second.m_AnalogCallbacks, "Dispatch"), true);
    h.renew(false);
    assert.equal(Object.hasOwn(second.m_AnalogCallbacks, "Dispatch"), false);
});

test("keyboard request activation and errors", () => {
    const h = harness();
    assert.equal(h.renew().active, true);
    assert.equal(h.renew(true, {keyboard : true}).active, true);
    assert.deepEqual(h.keyboard, [ "show" ]);
    assert.equal(h.renew().active, true);
    assert.deepEqual(h.keyboard, [ "show" ]);
    h.renew(false, {keyboard : true});
    assert.deepEqual(h.keyboard, [ "show", "show" ]);
    assert.equal(h.menuPatched(), false);
    assert.throws(() => h.renew(true, {keyboard : "true"}), /Invalid/);
    h.context.g_PopupManager.GetPopupForVROverlayKey = () => undefined;
    assert.throws(() => h.renew(true, {keyboard : true}), /keyboard is unavailable/);
});

test("menu lease suppresses only the physical controller", () => {
    const h = harness();
    assert.equal(h.renew().active, true);
    h.button(true, 1);
    h.button(false, 1);
    assert.equal(h.delivered.length, 0);
    assert.equal(h.activeButtons[1], false);
    assert.equal(h.sources.length, 0);
    for (const button of [27, 28]) {
        h.button(true, button);
        h.button(false, button);
    }
    h.button(true, 1, 2);
    h.button(true, 1, 1, 3);
    assert.equal(h.delivered.length, 6);
    assert.equal(h.renew(false).active, false);
    assert.equal(h.menuPatched(), false);
    h.button(true, 1);
    h.button(false, 1);
    assert.equal(h.delivered.length, 8);
});

test("menu waits for idle and renews expiry", () => {
    const h = harness();
    h.button(true, 1);
    assert.equal(h.renew().active, false);
    h.button(false, 1);
    assert.deepEqual(h.delivered.map(x => x.type), [ "vgp_onbuttondown", "vgp_onbuttonup" ]);
    assert.equal(h.renew().active, true);
    h.advance(800);
    assert.equal(h.renew().active, true);
    h.advance(900);
    assert.equal(h.menuPatched(), true);
    h.advance(100);
    assert.equal(h.menuPatched(), false);
    assert.equal(h.context.__controllerutilsInputFilterV1, undefined);
});

test("menu releases on serial mismatch", () => {
    const h = harness();
    h.renew();
    h.controllers[0].strSerialNumber = "ANOTHER";
    h.button(true, 1);
    assert.equal(h.delivered.length, 1);
    assert.equal(h.menuPatched(), false);
    assert.equal(h.renew().active, false);
});

test("menu tracks index changes and removal", () => {
    const h = harness();
    h.renew();
    h.controllers[0].nControllerIndex = 4;
    assert.equal(h.renew().active, false);
    h.source.m_rgControllers.set(4, {activeButtons : {}});
    assert.equal(h.renew().index, 4);
    h.controllers.length = 0;
    assert.equal(h.renew().active, false);
    assert.equal(h.menuPatched(), false);
});

test("menu retains another dispatch owner", () => {
    const h = harness();
    h.renew();
    const other = () => "new owner";
    h.nav.OnButtonActionInternal = other;
    assert.equal(h.renew().active, false);
    assert.equal(h.nav.OnButtonActionInternal, other);
    assert.throws(() => h.renew(), /dispatch owner/);
});

test("another menu owner can renew after expiry", () => {
    const h = harness();
    h.renew();
    assert.throws(() => h.renew(false, {owner : "other"}), /Another/);
    assert.equal(h.menuPatched(), true);
    h.advance(1000);
    assert.equal(h.renew(true, {owner : "other"}).active, true);
});

test("menu prototype replacement is rejected", () => {
    const h = harness();
    Object.getPrototypeOf(h.nav).OnButtonActionInternal = function changedVersion() {};
    assert.throws(() => h.renew(), /Unsupported/);
    assert.equal(h.menuPatched(), false);
});

test("reinstalling same filter preserves leases while updated filter replaces it", () => {
    const h = harness();
    assert.equal(h.renew(true, {systemOnly : true, tap : 0}).active, true);
    const first = h.context.__ctFilter;
    const same = vm.runInContext(`(${filterSource})`, h.context);
    assert.equal(same({serial, owner, enabled : true, systemOnly : true, tap : 0}).active, true);
    assert.equal(h.context.__ctFilter, first);
    const updatedSource = filterSource.replace('"use strict";', '"use strict";/*next*/');
    const updated = vm.runInContext(`(${updatedSource})`, h.context);
    assert.equal(updated({serial, owner, enabled : true, systemOnly : true, tap : 0}).active, true);
    assert.equal(h.context.__ctFilter, updated);
    assert.notEqual(h.context.__ctFilter, first);
});
console.log("steam input filter JS lifecycle tests passed");
