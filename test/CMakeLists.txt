configure_file(testdir.h.in ${CMAKE_CURRENT_BINARY_DIR}/testdir.h @ONLY)
include_directories(${CMAKE_CURRENT_BINARY_DIR})

add_executable(testpunctuation testpunctuation.cpp)
target_link_libraries(testpunctuation Fcitx5::Core Fcitx5::Module::Punctuation)
add_dependencies(testpunctuation punctuation punctuation.conf.in-fmt)
add_test(NAME testpunctuation COMMAND testpunctuation)

if (ENABLE_CLOUDPINYIN)
add_executable(testcloudpinyin testcloudpinyin.cpp)
target_link_libraries(testcloudpinyin Fcitx5::Core Fcitx5::Module::CloudPinyin)
add_dependencies(testcloudpinyin cloudpinyin copy-addon-cloudpinyin)
endif()

add_executable(testpinyinhelper testpinyinhelper.cpp)
target_link_libraries(testpinyinhelper Fcitx5::Core Fcitx5::Module::PinyinHelper)
add_dependencies(testpinyinhelper pinyin pinyin.conf.in-fmt pinyinhelper pinyinhelper.conf.in-fmt)
add_test(NAME testpinyinhelper COMMAND testpinyinhelper)

add_executable(testfullwidth testfullwidth.cpp)
target_link_libraries(testfullwidth Fcitx5::Core Fcitx5::Module::TestFrontend Fcitx5::Module::TestIM)
add_dependencies(testfullwidth fullwidth fullwidth.conf.in-fmt)
add_test(NAME testfullwidth COMMAND testfullwidth)

add_subdirectory(inputmethod)
add_executable(testchttrans testchttrans.cpp)
target_link_libraries(testchttrans Fcitx5::Core Fcitx5::Module::TestFrontend Fcitx5::Module::TestIM)
add_dependencies(testchttrans chttrans chttrans.conf.in-fmt copy-addon copy-testim)
add_test(NAME testchttrans COMMAND testchttrans)

add_subdirectory(addon)
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/pinyin")
configure_file(chinese-english.dict
               "${CMAKE_CURRENT_BINARY_DIR}/pinyin/chinese-english.dict"
               COPYONLY)
configure_file(english-translation.dict
               "${CMAKE_CURRENT_BINARY_DIR}/pinyin/english-translation.dict"
               COPYONLY)
configure_file(english-expansion.dict
               "${CMAKE_CURRENT_BINARY_DIR}/pinyin/english-expansion.dict"
               COPYONLY)
configure_file(customphrase "${CMAKE_CURRENT_BINARY_DIR}/pinyin/customphrase"
               COPYONLY)

find_program(
    TEST_COMP_SPELL_DICT comp-spell-dict
    HINTS "${FCITX_SYS_INSTALL_PREFIX}/lib/fcitx5/libexec"
          "${FCITX_SYS_INSTALL_PREFIX}/lib64/fcitx5/libexec")
if (NOT TEST_COMP_SPELL_DICT)
    message(FATAL_ERROR "comp-spell-dict is required by testpinyin")
endif()
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/spell")
set(TEST_ENGLISH_SPELL_DICT
    "${CMAKE_CURRENT_BINARY_DIR}/spell/en_dict.fscd")
add_custom_command(
    OUTPUT "${TEST_ENGLISH_SPELL_DICT}"
    COMMAND "${TEST_COMP_SPELL_DICT}" --comp-dict
            "${CMAKE_CURRENT_SOURCE_DIR}/english-spell-dict.txt"
            "${TEST_ENGLISH_SPELL_DICT}"
    DEPENDS english-spell-dict.txt
    VERBATIM)
add_custom_target(test-english-spell-dict
                  DEPENDS "${TEST_ENGLISH_SPELL_DICT}")

add_executable(testpinyin testpinyin.cpp)
target_link_libraries(testpinyin Fcitx5::Core Fcitx5::Module::TestFrontend)
add_dependencies(testpinyin pinyin pinyinhelper copy-addon copy-im
                 test-english-spell-dict)
add_test(NAME testpinyin COMMAND testpinyin)
add_executable(testtable testtable.cpp)
target_link_libraries(testtable Fcitx5::Core Fcitx5::Module::TestFrontend)
add_dependencies(testtable table copy-addon copy-im)
add_test(NAME testtable COMMAND testtable)

add_executable(testcustomphrase testcustomphrase.cpp ../im/pinyin/customphrase.cpp)
target_compile_definitions(testcustomphrase PRIVATE "-DFCITX_CUSTOM_PHRASE_TEST")
target_link_libraries(testcustomphrase Fcitx5::Utils LibIME::Core)
add_test(NAME testcustomphrase COMMAND testcustomphrase)

add_executable(testenglishtranslation testenglishtranslation.cpp
               ../im/pinyin/englishtranslation.cpp)
target_link_libraries(testenglishtranslation Fcitx5::Utils)
add_test(NAME testenglishtranslation COMMAND testenglishtranslation)

add_executable(testenglishexpansion testenglishexpansion.cpp
               ../im/pinyin/englishexpansion.cpp)
target_link_libraries(testenglishexpansion Fcitx5::Utils)
add_test(NAME testenglishexpansion COMMAND testenglishexpansion)

add_executable(testchineseenglish testchineseenglish.cpp
               ../im/pinyin/chineseenglish.cpp)
target_link_libraries(testchineseenglish Fcitx5::Utils)
add_test(NAME testchineseenglish COMMAND testchineseenglish)

add_executable(testenglishpreference testenglishpreference.cpp
               ../im/pinyin/englishpreference.cpp)
target_link_libraries(testenglishpreference Fcitx5::Utils)
add_test(NAME testenglishpreference COMMAND testenglishpreference)

add_executable(testaccuracylogger testaccuracylogger.cpp
               ../im/pinyin/accuracylogger.cpp)
target_link_libraries(testaccuracylogger Fcitx5::Utils)
add_test(NAME testaccuracylogger COMMAND testaccuracylogger)

add_executable(testshuangpintypo testshuangpintypo.cpp
               ../im/pinyin/shuangpintypo.cpp)
target_link_libraries(testshuangpintypo Fcitx5::Utils LibIME::Pinyin)
add_test(NAME testshuangpintypo COMMAND testshuangpintypo)

add_executable(testsymboldictionary testsymboldictionary.cpp ../im/pinyin/symboldictionary.cpp)
target_link_libraries(testsymboldictionary Fcitx5::Utils LibIME::Core)
add_test(NAME testsymboldictionary COMMAND testsymboldictionary)
