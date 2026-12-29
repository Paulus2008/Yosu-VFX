# Shortcuts.html from config/shortcuts.json: the default keys as they are delivered.
#   cmake -DKEYS=<json> -DOUTPUT=<html> -P WriteShortcuts.cmake
file(READ "${KEYS}" _json)
string(JSON _count LENGTH "${_json}")
math(EXPR _last "${_count} - 1")
set(_order "")
foreach(_i RANGE ${_last})
    string(JSON _id MEMBER "${_json}" ${_i})
    list(APPEND _order "${_id}")
endforeach()
list(SORT _order CASE INSENSITIVE)
set(_rows "")
foreach(_id IN LISTS _order)
    string(JSON _key GET "${_json}" "${_id}")
    string(REGEX REPLACE "([A-Z])" " \\1" _words "${_id}") # previousFrame -> Previous Frame
    string(SUBSTRING "${_words}" 0 1 _first)
    string(TOUPPER "${_first}" _first)
    string(SUBSTRING "${_words}" 1 -1 _rest)
    string(APPEND _rows "<tr><td>${_first}${_rest}</td><td><b>${_key}</b></td></tr>\n")
endforeach()
file(WRITE "${OUTPUT}" "<!DOCTYPE html>
<html><head><meta charset=\"utf-8\"><title>Yosu VFX: keyboard shortcuts</title>
<style>body{font-family:'Segoe UI',Arial,sans-serif;margin:24px}td{padding:3px 24px 3px 0}</style>
</head><body>
<h2>Keyboard shortcuts</h2>
<p>The keys as delivered. Settings &gt; Shortcuts shows and changes your own. On macOS, Ctrl is the Command key.</p>
<table>
${_rows}</table>
</body></html>
")
