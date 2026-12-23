-- DeepFit: code-driven mouth fitting for oral scenes (OStim / SexLab)
set_xmakever("3.0.0")

set_project("DeepFit")
set_version("1.2.16")
set_license("GPL-3.0")
set_languages("c++23")
set_warnings("allextra")
set_encodings("utf-8")

add_rules("mode.debug", "mode.releasedbg")

-- 1.2.0: alandtse's CommonLibSSE-NG (cloned into extern/commonlibsse-ng by the build workflow, or by hand:
--   git clone --depth 1 --branch v14.0.0 --recursive https://github.com/alandtse/CommonLibSSE-NG.git extern/commonlibsse-ng )
-- One DLL for Skyrim SE 1.5.97, AE 1.6.x and 1.7.99+ (the new Address Library). Configure with VR off:
--   xmake f -y -m releasedbg --skyrim_vr=n
includes("extern/commonlibsse-ng")

target("DeepFit")
    set_kind("shared")
    add_deps("commonlibsse-ng")
    add_rules("commonlibsse-ng.plugin", {
        name = "DeepFit",
        author = "riotguards",
        description = "Fits the mouth (lips, jaw, tongue, throat) to the partner in oral scenes"
    })
    add_files("src/**.cpp")
    add_headerfiles("src/**.h")
    add_includedirs("src")
    add_includedirs("extern/SKSEMenuFramework")
    set_pcxxheader("src/pch.h")
    -- 1.2.16 (z99): DeepFit.cpp holds more sections than the compiler's default object format allows (C1128)
    if is_plat("windows") then
        add_cxflags("/bigobj")
    end
