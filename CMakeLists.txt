cmake_minimum_required(VERSION 3.20)
project(opentruck_server C CXX)

if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/shared/otp.h")
  message(FATAL_ERROR "shared/ is empty. Run: git submodule update --init")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")  # static CRT, single exe
add_compile_definitions(_CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN NOMINMAX)

# Monocypher (player keys, docs/04 "Player keys and roles"): run shared\tools\fetch_monocypher.ps1 first.
set(MONOCYPHER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/monocypher" CACHE PATH "Monocypher root (contains monocypher.h)")
if(NOT EXISTS "${MONOCYPHER_DIR}/monocypher.h")
  message(FATAL_ERROR "Monocypher not found at ${MONOCYPHER_DIR}. Run shared/tools/fetch_monocypher.ps1 (Linux: shared/tools/linux/fetch_deps.sh).")
endif()
add_library(monocypher STATIC ${MONOCYPHER_DIR}/monocypher.c)
target_include_directories(monocypher PUBLIC "${MONOCYPHER_DIR}")

# Luau + LuaBridge3 (server plugins, Plugins-Plan.md): run shared\tools\fetch_luau.ps1 first. Only the VM and the compiler.
set(LUAU_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/luau" CACHE PATH "Luau root (contains VM/, Compiler/)")
set(LUABRIDGE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/luabridge3" CACHE PATH "LuaBridge3 root (contains LuaBridge/)")
if(NOT EXISTS "${LUAU_DIR}/VM/include/lua.h" OR NOT EXISTS "${LUABRIDGE_DIR}/LuaBridge/LuaBridge.h")
  message(FATAL_ERROR "Luau/LuaBridge3 not found at ${LUAU_DIR} / ${LUABRIDGE_DIR}. Run shared/tools/fetch_luau.ps1 (Linux: shared/tools/linux/fetch_deps.sh).")
endif()
file(GLOB LUAU_SOURCES ${LUAU_DIR}/Common/src/*.cpp ${LUAU_DIR}/Ast/src/*.cpp ${LUAU_DIR}/Bytecode/src/*.cpp ${LUAU_DIR}/Compiler/src/*.cpp ${LUAU_DIR}/VM/src/*.cpp)
add_library(luau STATIC ${LUAU_SOURCES})
target_include_directories(luau PUBLIC "${LUAU_DIR}/Common/include" "${LUAU_DIR}/Ast/include" "${LUAU_DIR}/Bytecode/include" "${LUAU_DIR}/Compiler/include"
                                       "${LUAU_DIR}/VM/include")
if(MSVC)
  target_compile_options(luau PRIVATE /W0 /bigobj)
endif()

# SQLite (plugin storage): one public-domain C file, downloaded on the first configure and checked against the hash on sqlite.org.
# Without internet: unpack sqlite-amalgamation-3550000.zip yourself and set SQLITE_DIR.
set(SQLITE_NAME sqlite-amalgamation-3550000)
set(SQLITE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/${SQLITE_NAME}" CACHE PATH "SQLite amalgamation (contains sqlite3.c)")
if(NOT EXISTS "${SQLITE_DIR}/sqlite3.c")
  set(SQLITE_ZIP "${CMAKE_BINARY_DIR}/${SQLITE_NAME}.zip")
  file(DOWNLOAD "https://www.sqlite.org/2026/${SQLITE_NAME}.zip" "${SQLITE_ZIP}"
       EXPECTED_HASH SHA3_256=d1ae05ff834bde94ce8d795034d3727ea12fae09711b96703539ba580b824214 TLS_VERIFY ON)
  file(ARCHIVE_EXTRACT INPUT "${SQLITE_ZIP}" DESTINATION "${CMAKE_CURRENT_SOURCE_DIR}/third_party")
endif()
add_library(sqlite3 STATIC ${SQLITE_DIR}/sqlite3.c)
target_include_directories(sqlite3 SYSTEM PUBLIC "${SQLITE_DIR}")
target_compile_definitions(sqlite3 PRIVATE SQLITE_THREADSAFE=0 SQLITE_OMIT_LOAD_EXTENSION SQLITE_DQS=0 SQLITE_DEFAULT_MEMSTATUS=0)
if(MSVC)
  target_compile_options(sqlite3 PRIVATE /W0)
endif()

# Build id for the log (OT_GIT_REV in ot_rev.h): git describe of the repo, checked on every build (shared/cmake/git_rev.cmake).
set(OT_REV_DIR "${CMAKE_BINARY_DIR}/generated")
add_custom_target(ot_rev
  COMMAND ${CMAKE_COMMAND} -DREPO=${CMAKE_CURRENT_SOURCE_DIR} -DOUT=${OT_REV_DIR}/ot_rev.h
          -P ${CMAKE_CURRENT_SOURCE_DIR}/shared/cmake/git_rev.cmake
  BYPRODUCTS ${OT_REV_DIR}/ot_rev.h VERBATIM)

add_executable(opentruck_server src/main.cpp src/options.cpp src/players.cpp src/secure_login.cpp src/recovery.cpp src/devices.cpp src/parked.cpp src/props.cpp src/props_layouts.cpp src/props_rules.cpp src/traffic.cpp src/traffic_handover.cpp src/jobs.cpp src/job_reports.cpp src/companies.cpp src/weather.cpp src/ghost.cpp src/rules.cpp src/host_zones.cpp src/zone_list.cpp src/zone_label.cpp src/mapstyle.cpp src/mapfeed.cpp src/domain.cpp src/raycast.cpp src/chat.cpp src/chat_filter.cpp src/command_list.cpp src/groups.cpp src/validate.cpp src/vehicle_info.cpp src/money.cpp src/playtime.cpp src/web.cpp src/info.cpp src/web_send.cpp src/admin/bans.cpp src/admin/shared_bans.cpp src/admin/allowlist.cpp src/admin/password.cpp src/admin/roles.cpp src/admin/http.cpp src/admin/api.cpp src/admin/webapi.cpp src/admin/activity.cpp src/admin/modlog.cpp src/admin/reports.cpp src/admin/page.cpp
               src/plugins/plugins.cpp src/plugins/api.cpp src/plugins/toml.cpp src/plugins/settings.cpp src/plugins/typings.cpp src/plugins/api_world.cpp src/plugins/api_chat.cpp src/plugins/api_props.cpp src/plugins/api_raycast.cpp src/plugins/api_net.cpp src/plugins/api_menu.cpp src/plugins/api_contact.cpp src/plugins/api_zones.cpp src/plugins/api_rules.cpp src/plugins/api_store.cpp src/plugins/api_db.cpp src/plugins/api_money.cpp src/plugins/api_jobs.cpp src/plugins/api_bus.cpp src/plugins/api_http.cpp src/plugins/store_files.cpp src/plugins/lua_json.cpp src/plugins/bundle.cpp src/plat.cpp)
# Plugin IDE typings from the binding table (docs/18): regenerated on every build so they can't drift from api.cpp.
# The plugins repo takes its copies from here (its tools/update_typings.ps1).
set(OT_TYPINGS_DIR "${CMAKE_BINARY_DIR}/typings")
add_custom_command(TARGET opentruck_server POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory "${OT_TYPINGS_DIR}"
  COMMAND $<TARGET_FILE:opentruck_server> --api-stub "${OT_TYPINGS_DIR}"
  # job point table for ot.jobs.nearest (docs/11 "Company table"), read from next to the exe
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/data/companies.txt" "$<TARGET_FILE_DIR:opentruck_server>/companies.txt"
  VERBATIM)
add_dependencies(opentruck_server ot_rev)
# The protocol header is shared with the client core.
target_include_directories(opentruck_server PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/shared" "${OT_REV_DIR}")
target_include_directories(opentruck_server SYSTEM PRIVATE "${LUABRIDGE_DIR}")  # no /W4 noise from its templates
target_link_libraries(opentruck_server PRIVATE monocypher luau sqlite3)
if(WIN32)
  target_link_libraries(opentruck_server PRIVATE ws2_32 bcrypt winhttp)
else()
  find_package(Threads REQUIRED)
  target_link_libraries(opentruck_server PRIVATE Threads::Threads resolv)  # resolv: SRV records (domain.cpp)
  find_package(CURL)  # ot.http (libcurl4-openssl-dev on Debian and Ubuntu)
  if(CURL_FOUND)
    target_link_libraries(opentruck_server PRIVATE CURL::libcurl)
    target_compile_definitions(opentruck_server PRIVATE OT_CURL)
  else()
    message(WARNING "libcurl not found: the server builds, but plugins can't make web requests")
  endif()
endif()
if(MSVC)
  target_compile_options(opentruck_server PRIVATE /W4)
endif()

add_executable(secure_selftest test/secure_selftest.cpp)  # shared/secure.h; exit code = failures
target_include_directories(secure_selftest PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/shared")
target_link_libraries(secure_selftest PRIVATE monocypher)
