# Names for the crash reports (backend/Diagnostics/CrashSymbols): functions
# and lines only, no types, so the code stays the same and the file small.
#   fx_line_symbols(<target>)   compiles with line tables
#   fx_symbol_file(<target>)    the same, and <target>.pdb beside the program
# Paths in them begin at the source folder: nobody's home folder is delivered.
function(fx_line_symbols target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /Z7)
    elseif(MINGW AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(${target} PRIVATE
                $<$<COMPILE_LANGUAGE:C,CXX>:-gcodeview> $<$<COMPILE_LANGUAGE:C,CXX>:-gline-tables-only>
                $<$<COMPILE_LANGUAGE:C,CXX>:-gno-codeview-command-line>
                "$<$<COMPILE_LANGUAGE:C,CXX>:-ffile-prefix-map=${CMAKE_SOURCE_DIR}=.>")
    endif()
endfunction()

function(fx_symbol_file target)
    fx_line_symbols(${target})
    if(MSVC)
        target_link_options(${target} PRIVATE /DEBUG /OPT:REF /OPT:ICF)
    elseif(MINGW AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_link_options(${target} PRIVATE "LINKER:--pdb=$<TARGET_FILE_DIR:${target}>/${target}.pdb"
                "LINKER:-Xlink=-pdbaltpath:${target}.pdb" "LINKER:-Xlink=-pdbsourcepath:C:/YosuVFX")
    endif()
endfunction()
