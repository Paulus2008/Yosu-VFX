# THIRD_PARTY_NOTICES.html from licenses/components.json.
#   cmake -DCOMPONENTS=<json> -DPORTS=<vcpkg share> -DOUTPUT=<html> -P WriteNotices.cmake
file(READ "${COMPONENTS}" _json)
string(JSON _count LENGTH "${_json}" components)
math(EXPR _last "${_count} - 1")
set(_rows "")
foreach(_i RANGE ${_last})
    foreach(_key IN ITEMS name version port licence use url text platform)
        string(JSON _${_key} ERROR_VARIABLE _missing GET "${_json}" components ${_i} ${_key})
        if(_missing)
            set(_${_key} "")
        endif()
    endforeach()
    if(_port)
        file(GLOB _spdx "${PORTS}/${_port}/vcpkg.spdx.json")
        if(NOT _spdx AND _port STREQUAL "svt-av1")
            set(_spdx "${PORTS}/SVT-AV1/vcpkg.spdx.json")
        endif()
        if(EXISTS "${_spdx}")
            file(READ "${_spdx}" _about)
            string(JSON _version ERROR_VARIABLE _missing GET "${_about}" packages 0 versionInfo)
            string(REGEX REPLACE "#[0-9]+$" "" _version "${_version}")
        endif()
    endif()
    if(IFW_VERSION AND _name STREQUAL "Qt Installer Framework") # the one that makes the setup
        set(_version "${IFW_VERSION}")
    endif()
    if(_platform)
        string(APPEND _use " (${_platform} only)")
    endif()
    string(APPEND _rows "<tr><td><b>${_name}</b></td><td>${_version}</td><td><a href=\"${_text}\">${_licence}</a></td>"
            "<td>${_use}</td><td><a href=\"${_url}\">Link</a></td></tr>\n")
endforeach()
file(WRITE "${OUTPUT}" "<!DOCTYPE html>
<html><head><meta charset=\"utf-8\"><title>Yosu VFX: third party notices</title>
<style>body{font-family:'Segoe UI',Arial,sans-serif;margin:24px}td,th{padding:4px 10px 4px 0;text-align:left;vertical-align:top}</style>
</head><body>
<h2>Third party notices</h2>
<p>Yosu VFX is delivered with the works of others listed here. Each is under its own license; the
complete texts are in this folder.</p>
<p><b>GNU LGPL (Qt, FFmpeg).</b> Both are separate dynamic libraries beside the program. You may
replace them by builds of your own with the same interface. Their complete source code is at the
addresses below; FFmpeg is built from the release with the patches of its vcpkg port and the options that
<i>avcodec_configuration()</i> returns, without <i>--enable-gpl</i> and <i>--enable-nonfree</i>. The sources of
exactly these versions, with the patches and those of the Qt Installer Framework (GPL), are in the archive
<i>YosuVFX-&lt;version&gt;-Sources.zip</i> beside the download of the program.</p>
<table>
<tr><th>Work</th><th>Version</th><th>License</th><th>Used as</th><th>Source</th></tr>
${_rows}</table>
<p>All names of products and companies belong to their owners and are used only to say what the program works with.
ASIO is a trademark and software of Steinberg Media Technologies GmbH. Dolby Atmos is a
trademark of Dolby Laboratories. Vulkan is a trademark of the Khronos Group. Apple ProRes is a
trademark of Apple Inc., Avid DNxHR of Avid Technology, Inc., NDI of Vizrt NDI AB. The encoders for ProRes and
DNxHR are those of FFmpeg; neither Apple nor Avid has approved or certified them. The ADM BWF export
is an implementation of public specifications; it is not certified by Dolby.</p>
</body></html>
")
