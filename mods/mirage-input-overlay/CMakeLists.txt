# Input Overlay: a native first-party mod (cmake/FirstPartyMods.cmake), built against loader/include/ only
mirage_native_mod(mirage-input-overlay SOURCES overlay.cpp input_layout.cpp LIBS glaze::glaze)
