# Accept GNU and LLVM objdump -p records. A valid import list by itself
# does not tell us that this DLL is loadable by the Windows x64 application.
function(lsx_check_windows_imports binary table in_package)
    string(TOLOWER "${table}" table)
    if(NOT table MATCHES ":[ \t]+file format[ \t]+(pei|coff)-x86-64([ \t\r\n]|$)")
        message(FATAL_ERROR "Expected a Windows x64 PE image: ${binary}")
    endif()
    string(REGEX MATCHALL "dll name:[ \t]*[^\r\n \t]+" imports "${table}")
    if(NOT imports)
        message(FATAL_ERROR "Cannot verify PE imports: ${binary}")
    endif()
    set(windows_dlls advapi32 authz bcrypt bcryptprimitives cabinet cfgmgr32 comctl32 comdlg32
        crypt32 d2d1 d3d9 d3d11 d3d12 d3dcompiler_47 dbghelp dnsapi dwmapi dwrite dxgi dxguid
        gdi32 glu32 hid imm32 iphlpapi kernel32 kernelbase mpr msimg32 mscms msvcrt netapi32
        ntdll ole32 oleaut32 opengl32 powrprof propsys psapi rpcrt4 secur32 setupapi
        shcore shell32 shlwapi user32 userenv ucrtbase usp10 uxtheme version winhttp
        wininet winmm winspool wintrust wldap32 ws2_32 wtsapi32)
    foreach(entry IN LISTS imports)
        string(REGEX REPLACE "^dll name:[ \t]*" "" dll "${entry}")
        string(REGEX REPLACE "[.]dll$" "" base "${dll}")
        if(NOT dll IN_LIST in_package AND NOT base IN_LIST windows_dlls
           AND NOT dll MATCHES "^(api-ms-|ext-ms-|winspool[.]drv$)")
            message(FATAL_ERROR "Review missing Windows runtime: ${dll} (imported by ${binary})")
        endif()
    endforeach()
endfunction()
