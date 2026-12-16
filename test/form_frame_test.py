# form_frame_test.py - the frame around a whole form is shown once per form (1.5.4), fields and buttons always.
# Against the test base: 1CTestBase\run_mcp.ps1 -NoClient -Keep, then python test/form_frame_test.py
import json, time, urllib.request
import win32gui, win32process

fails = 0


def call(tool, **a):
    b = json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": tool, "arguments": a}}).encode()
    rq = urllib.request.Request("http://127.0.0.1:18777/mcp", b, {"Content-Type": "application/json",
                                                                  "Authorization": "Bearer test-token-0123456789"})
    r = json.loads(urllib.request.urlopen(rq, timeout=60).read())["result"]
    return json.loads(r["content"][0]["text"])


frame = int(call("forms")["forms"][0]["hwnd"], 16)
pid = win32process.GetWindowThreadProcessId(frame)[1]


def seen():
    n = {"1cmcpHighlight": 0, "1cmcpCallout": 0}

    def cb(h, _):
        c = win32gui.GetClassName(h)
        if c in n and win32gui.IsWindowVisible(h) and win32process.GetWindowThreadProcessId(h)[1] == pid:
            n[c] += 1
        return True
    win32gui.EnumWindows(cb, None)
    return n["1cmcpHighlight"], n["1cmcpCallout"]


def step(what, want, tool, **a):
    global fails
    time.sleep(5)  # the previous frame and note are gone
    call(tool, **a)
    time.sleep(0.4)
    got = seen()
    ok = got[0] == want[0] and want[1] in (None, got[1])  # None: the note depends on the banner setting
    fails += not ok
    print("PASS" if ok else "FAIL", what, "(strips, notes) =", got, "" if ok else "want %s" % (want,))


h = "0x%08X" % frame
step("first action in the form: frame and note", (4, 1), "run_code", code="Результат=1;", form=h, say="Проверка")
step("second action: note only", (0, 1), "run_code", code="Результат=1;", form=h, say="Проверка")
step("code without a form: no frame of the program", (0, None), "run_code", code="Результат=1;", say="Проверка")
ctl = [c for c in call("form_controls", values=False)["controls"] if c["kind"] == "поле" and c.get("visible", True) and c.get("name")]
step("highlight of a field: frame and note", (4, 1), "highlight", control=ctl[0]["name"], seconds=2, say="Проверка")
step("highlight of the whole form on request: frame and note", (4, 1), "highlight", form=h, seconds=2, say="Проверка")
print("FAILS:", fails)
