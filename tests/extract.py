"""Compile selected production BLE functions against a deterministic controller stub."""
from pathlib import Path
import re,sys
src = Path(sys.argv[1]) / 'app' / 'src'
source = src / 'ble.c'
s=source.read_text()
def function(name):
    m=re.search(r'^(?:static )?(?:bool|int|void|enum bt_security_err|char \*|bt_addr_le_t \*)\s*'+name+r'\([^;]*?\)\s*\{',s,re.M)
    if not m: raise ValueError(name)
    start=m.start();i=m.end();depth=1;string=None;line_comment=False;block_comment=False
    while depth:
        c=s[i];n=s[i+1] if i+1<len(s) else ''
        if line_comment:
            if c=='\n':line_comment=False
        elif block_comment:
            if c=='*' and n=='/':block_comment=False;i+=1
        elif string:
            if c=='\\':i+=1
            elif c==string:string=None
        elif c=='/' and n=='/':line_comment=True;i+=1
        elif c=='/' and n=='*':block_comment=True;i+=1
        elif c in ('"',"'"):string=c
        elif c=='{':depth+=1
        elif c=='}':depth-=1
        i+=1
    return s[start:i]+'\n'
chunks=[s[s.index('enum advertising_type'):s.index('#define DEVICE_NAME ')],s[s.index('static struct bt_data zmk_ble_ad'):s.index('static int start_connectable_advertising')]]
for name in ['start_connectable_advertising','zmk_ble_active_profile_is_open','zmk_ble_profile_is_open','zmk_ble_profile_is_connected','zmk_ble_profile_index','zmk_ble_active_profile_addr']:chunks.append(function(name))
chunks.append(s[s.index('#define CHECKED_ADV_STOP'):s.index('static int update_advertising_now')])
for name in ['update_advertising_now','retry_advertising_callback']:chunks.append(function(name))
chunks.append('K_WORK_DELAYABLE_DEFINE(advertising_retry_work, retry_advertising_callback);\n')
chunks.append(function('update_advertising_callback'));chunks.append('K_WORK_DEFINE(update_advertising_work, update_advertising_callback);\n')
for name in ['update_advertising','zmk_ble_prof_select','is_conn_active_profile','connected','disconnected','pairing_allowed_for_current_profile','auth_pairing_accept','auth_pairing_complete','auth_pairing_failed']:chunks.append(function(name))
Path('production.inc').write_text('\n'.join(chunks))
print('Extracted actual production functions from',source)

hog = (src / 'hog.c').read_text()
Path("hog.c").write_text(hog[hog.index("/* Consolidate only adjacent"):hog.index("K_WORK_DEFINE(hog_mouse_work")])
start = hog.index("int zmk_hog_send_mouse_report")
Path("mouse_send.c").write_text(hog[start:hog.index("#endif // IS_ENABLED(CONFIG_ZMK_POINTING)", start)])
hold = (src / 'behaviors' / 'behavior_hold_tap.c').read_text()
start = hold.index('static void decide_hold_preferred(')
Path('hold.c').write_text(hold[start:hold.index('\n}', start)+2]+'\n')

# Compile the production thumb deadline logic with a deterministic clock.
keymap = (Path(__file__).resolve().parents[1] / "config/boards/shields/sosho/sosho.keymap").read_text()
behavior = keymap.split("sosho_num: sosho_num {", 1)[1].split("};", 1)[0]
assert "hold-trigger-key-positions" not in behavior
assert 'tapping-term-ms = <220>;' in behavior and 'flavor = "hold-preferred";' in behavior
assert 'if (!sosho_thumb_pair(undecided_hold_tap, ev))' in hold
assert 'sosho_thumb_expired(hold_tap, event.timestamp)' in hold
assert 'active_hold_taps[i].thumb_deadline = 0;' in hold

# Exercise the exact guard that switches between standard and fast Layer-Tap.
start = hold.index('if ((event.position == ')
end = hold.index(' {',start)
with Path("hold.c").open("a") as f:
    f.write("""
#define SPACE 44
#define DT_NODELABEL(x) x
#define DT_NODE_EXISTS(x) 1
#define lt 1
#define DEVICE_DT_GET(x) (x)
static int fast_space(int pos, int code, int dev) {
    struct { int position; } event={pos};
    struct key { int param2; } key={code}, *binding=&key;
    """ + hold[start:end] + """ return 1;
    return 0;
}
""")

    start = hold.index('static bool sosho_thumb_pair(')
    end = hold.index('static void decide_retro_tap(', start)
    f.write(hold[start:end])

# Exercise the same startup policy used by the right half, without a radio.
s = (src / 'split/bluetooth/central.c').read_text()
assert "k_work_reschedule(&startup_scan" in s
Path("boot_gate.inc").write_text(s[s.index("static int64_t host_seen"):s.index("static void resume_split_scan")] +
                                 function("defer_split_scan"))
