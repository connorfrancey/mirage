# TAS Studio: a native first-party mod built strictly against loader/include/, glaze and imgui.
mirage_native_mod(mirage-tas
    SOURCES merp_view.cpp tas_client.cpp studio.cpp
    LIBS glaze::glaze imgui)
