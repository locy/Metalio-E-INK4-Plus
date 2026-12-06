# 有聲書解碼：EchoPoint（GPL-3.0）的 MP3 讀取與 16 kHz 單聲道管線，minimp3（CC0）、sonic（Apache-2.0）原樣保留
idf_component_register(
    SRCS "ByteSource.cpp" "TrackReader.cpp" "Mp3Reader.cpp" "PcmPipeline.cpp" "minimp3.c" "sonic.c"
    INCLUDE_DIRS ".")
set_source_files_properties(minimp3.c PROPERTIES COMPILE_OPTIONS "-w")
set_source_files_properties(sonic.c PROPERTIES COMPILE_OPTIONS "-Wno-unused-parameter")
