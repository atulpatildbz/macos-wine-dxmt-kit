#!/usr/bin/env bash
# Inspect a running Wine process's live Cocoa NSWindow / NSView / CAMetalLayer
# hierarchy using lldb. Useful when Metal frames render (e.g. in .gputrace)
# but the on-screen window is black or blank.
#
# Usage: scripts/inspect_cocoa_views.sh <pid>
set -euo pipefail

if [[ $# -lt 1 ]]; then
  echo "Usage: $0 <wine-pid>" >&2
  exit 1
fi

PID="$1"
TMP_OUT="$(mktemp /tmp/wine_views.XXXXXX)"
trap 'rm -f "$TMP_OUT"' EXIT

lldb -b -p "$PID" \
  -o "expr -l objc++ -- typedef void*(*fn_s)(const char*); typedef void*(*fn_m0)(void*,void*); typedef void*(*fn_m1)(void*,void*,long); typedef long(*fn_ml)(void*,void*); typedef char(*fn_mc)(void*,void*); typedef void*(*fn_fopen)(const char*,const char*); typedef int(*fn_fprintf)(void*,const char*,...); typedef int(*fn_fclose)(void*); fn_s _s = (fn_s)sel_registerName; fn_s _cls = (fn_s)objc_getClass; fn_m0 _m0 = (fn_m0)objc_msgSend; fn_m1 _m1 = (fn_m1)objc_msgSend; fn_ml _ml = (fn_ml)objc_msgSend; fn_mc _mc = (fn_mc)objc_msgSend; fn_fprintf _pr = (fn_fprintf)fprintf; void *_fp = ((fn_fopen)fopen)(\"${TMP_OUT}\",\"w\"); void *_app = _m0(_cls(\"NSApplication\"), _s(\"sharedApplication\")); void *_ws = _m0(_app, _s(\"windows\")); long _cnt = _ml(_ws, _s(\"count\")); _pr(_fp, \"app=%p windows=%ld\\n\", _app, _cnt); for (long _idx = 0; _idx < _cnt; _idx++) { void *_win = _m1(_ws, _s(\"objectAtIndex:\"), _idx); int _vis = (int)_mc(_win, _s(\"isVisible\")); long _lvl = _ml(_win, _s(\"level\")); void *_ttl = _m0(_win, _s(\"title\")); void *_cv = _m0(_win, _s(\"contentView\")); void *_sub = _cv ? _m0(_cv, _s(\"_subtreeDescription\")) : 0; _pr(_fp, \"=== WIN %ld %p vis=%d lvl=%ld title=%s ===\\n%s\\n\", _idx, _win, _vis, _lvl, _ttl ? (const char*)_m0(_ttl, _s(\"UTF8String\")) : \"\", _sub ? (const char*)_m0(_sub, _s(\"UTF8String\")) : \"(null)\"); } ((fn_fclose)fclose)(_fp);" \
  -o "detach" >/dev/null 2>&1

cat "$TMP_OUT"
