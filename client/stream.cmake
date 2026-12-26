set(MOON "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/moonlight")
file(GLOB MOON_SOURCES CONFIGURE_DEPENDS "${MOON}/src/*.c" "${MOON}/enet/*.c")
add_library(moonlight STATIC ${MOON_SOURCES}
    ${MOON}/nanors/rs.c
    ${MOON}/nanors/deps/obl/oblas_common.c
    ${MOON}/nanors/deps/obl/oblas_lite.c)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(OpenSSL REQUIRED)
  find_package(EXPAT REQUIRED)
  find_package(Threads REQUIRED)
  pkg_check_modules(STREAM REQUIRED IMPORTED_TARGET libavcodec libavutil libswscale opus sdl2)
  target_include_directories(moonlight PUBLIC ${MOON}/src PRIVATE
      ${MOON}/enet/include ${MOON}/nanors ${MOON}/nanors/deps ${MOON}/nanors/deps/obl)
  target_compile_definitions(moonlight PRIVATE HAS_SOCKLEN_T HAS_FCNTL HAS_POLL HAS_INET_PTON
      HAS_INET_NTOP HAS_MSGHDR_FLAGS HAS_GETADDRINFO HAS_GETNAMEINFO)
  target_link_libraries(moonlight PUBLIC OpenSSL::Crypto EXPAT::EXPAT Threads::Threads m)
  target_link_libraries(RemoteX PRIVATE moonlight PkgConfig::STREAM)
  return()
endif()
set(NATIVE "" CACHE PATH "Moonlight Qt v23 Windows x64 dependencies")
if(NOT EXISTS "${NATIVE}/lib/x64/libcrypto.lib")
  message(FATAL_ERROR "Set NATIVE to the extracted windows-x64.zip path")
endif()
target_include_directories(moonlight PUBLIC ${MOON}/src ${NATIVE}/include ${NATIVE}/include/x64
    PRIVATE ${MOON}/enet/include ${MOON}/nanors ${MOON}/nanors/deps ${MOON}/nanors/deps/obl)
target_compile_definitions(moonlight PRIVATE HAS_SOCKLEN_T HAS_QOS_FLOWID=1 HAS_PQOS_FLOWID=1 _CRT_SECURE_NO_WARNINGS)
target_compile_options(moonlight PRIVATE /std:c11 /experimental:c11atomics)
target_link_directories(moonlight PUBLIC ${NATIVE}/lib/x64)
target_link_libraries(moonlight PUBLIC libcrypto libexpat ws2_32 winmm iphlpapi qwave)
target_link_libraries(RemoteX PRIVATE moonlight avcodec avutil swscale opus SDL2)
foreach(name avcodec-63 avutil-61 swscale-10 opus SDL2 SDL3 libcrypto-3-x64 libssl-3-x64 libexpat dav1d)
  install(FILES "${NATIVE}/lib/x64/${name}.dll" DESTINATION bin)
endforeach()
install(FILES "${Qt6_DIR}/../../../plugins/tls/qopensslbackend.dll" DESTINATION plugins/tls)

