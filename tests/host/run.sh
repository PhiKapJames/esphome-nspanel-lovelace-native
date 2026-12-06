#!/bin/sh
# Host-side tests. Mirrors the ESP-IDF compile flags (-fno-exceptions -fno-rtti)
# that the crash fixes in the component exist because of.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
repo=$(dirname "$(dirname "$here")")

out=$(mktemp -d "${TMPDIR:-/tmp}/nspanel-tests.XXXXXX")
trap 'rm -rf "$out"' EXIT
component="$repo/components/nspanel_lovelace"
status=0
# The weather panel tests compare production date keys against localtime under
# a known timezone.
export TZ=UTC
for test in test_helpers test_list_storage test_list_parser test_display_dim test_process_command test_subscription_count test_weather_forecast test_weather_panel test_weather_entity test_display_queue test_itext_render test_upload_response test_upload_http test_upload_job test_upload_worker test_upload_worker_idf test_upload_staging test_upload_reply test_upload_startup test_upload_admission test_upload_session test_upload_uart_transport test_upload_end test_upload_baud_fallback; do
  echo "--- $test ---"
  want_json=no
  json_flags=""
  if [ "$test" = test_weather_panel ] && [ -n "${ARDUINOJSON_DIR:-}" ]; then
    want_json=yes
    json_flags="-DHOST_ARDUINOJSON -I${ARDUINOJSON_DIR}"
  fi
  pages=stub-pages
  if [ "$test" = test_display_queue ]; then pages=real-pages; fi
  python3 "$here/panel_sources.py" "$component" "$out" "$want_json" "$pages"
  set --
  if [ "$test" = test_display_dim ] || [ "$test" = test_process_command ] || [ "$test" = test_subscription_count ] || [ "$test" = test_weather_panel ] || [ "$test" = test_weather_entity ] || [ "$test" = test_display_queue ] || [ "$test" = test_itext_render ] || [ "$test" = test_upload_end ] || [ "$test" = test_upload_baud_fallback ]; then
    for file in config entity page_item_base page_base page_items pages card_base card_items cards page_manager page_item_visitor; do
      set -- "$@" "$component/$file.cpp"
    done
  fi
  if [ "$test" = test_upload_http ]; then
    set -- "$@" "$component/upload_http_idf.cpp"
    json_flags="-DUSE_NSPANEL_TFT_UPLOAD -DNSPANEL_TFT_UPLOAD_HARDENED -I$here/idf_fake"
  fi
  if [ "$test" = test_upload_worker ] || [ "$test" = test_upload_staging ] || [ "$test" = test_upload_reply ] || [ "$test" = test_upload_startup ] || [ "$test" = test_upload_admission ] || [ "$test" = test_upload_session ] || [ "$test" = test_upload_uart_transport ]; then
    json_flags="-DUSE_NSPANEL_TFT_UPLOAD -DNSPANEL_TFT_UPLOAD_HARDENED"
  fi
  if [ "$test" = test_upload_worker_idf ]; then
    json_flags="-DUSE_NSPANEL_TFT_UPLOAD -DNSPANEL_TFT_UPLOAD_HARDENED -I$here/idf_fake"
  fi
  if [ "$test" = test_upload_baud_fallback ]; then
    json_flags="-I$here/idf_fake"
  fi
  # The ArduinoJson-consuming apply_weather_forecast leg runs only when the
  # caller points at the real ArduinoJson 7 include directory (the firmware
  # dependency, e.g. a managed_components/bblanchon__arduinojson/src copy);
  # the plain runners stay dependency-free and cover the non-JSON paths.
  # Do not let string pooling hide type-name pointer comparisons.
  if g++ -std=gnu++17 -O2 -fno-merge-constants -Wall -Wextra -Wno-unused-parameter -fno-exceptions -fno-rtti ${CXXFLAGS:-} ${json_flags} \
    -I "$here" -I "$component" -I "$out" \
    "$here/$test.cpp" "$@" -o "$out/$test"; then
    TZ=UTC "$out/$test" || status=1
  else
    status=1
  fi
done

# Explicit PSRAM-allocator leg for the storage spike: compile only
# test_list_storage with -DUSE_PSRAM so the PSRAMAllocator path is exercised.
# Kept separate (not via CXXFLAGS) so MALLOC_CAP_* fakes do not affect other tests.
echo "--- test_list_storage (PSRAM) ---"
out_psram=$(mktemp -d "${TMPDIR:-/tmp}/nspanel-tests-psram.XXXXXX")
python3 "$here/panel_sources.py" "$component" "$out_psram" no stub-pages
if g++ -std=gnu++17 -O2 -fno-merge-constants -Wall -Wextra -Wno-unused-parameter -fno-exceptions -fno-rtti -DUSE_PSRAM \
  -I "$here" -I "$component" -I "$out_psram" \
  "$here/test_list_storage.cpp" -o "$out_psram/test_list_storage"; then
  TZ=UTC "$out_psram/test_list_storage" || status=1
else
  status=1
fi
rm -rf "$out_psram"

# USE_PSRAM compile+run leg for the dispatch/index sites in test_process_command.
# Regression coverage only, not a demonstrated reproduction: under host gnu++17
# std::string(psram_string) may be well-formed via the string-view constructor,
# while the target C++20 build is the one that failed.
echo "--- test_process_command (PSRAM) ---"
out_psram2=$(mktemp -d "${TMPDIR:-/tmp}/nspanel-tests-psram2.XXXXXX")
printf '#ifndef USE_PSRAM\n#error USE_PSRAM not defined\n#endif\nint main(){return 0;}\n' > "$out_psram2/guard.cpp"
python3 "$here/panel_sources.py" "$component" "$out_psram2" no stub-pages
set -- "$component/config.cpp" "$component/entity.cpp" "$component/page_item_base.cpp" "$component/page_base.cpp" "$component/page_items.cpp" "$component/pages.cpp" "$component/card_base.cpp" "$component/card_items.cpp" "$component/cards.cpp" "$component/page_manager.cpp" "$component/page_item_visitor.cpp"
if g++ -std=gnu++17 -O2 -fno-merge-constants -Wall -Wextra -Wno-unused-parameter -fno-exceptions -fno-rtti -DUSE_PSRAM   -I "$here" -I "$component" -I "$out_psram2"   "$here/test_process_command.cpp" "$@" -o "$out_psram2/test_process_command"; then
  TZ=UTC "$out_psram2/test_process_command" >/dev/null 2>&1 || status=1
else
  status=1
fi
rm -rf "$out_psram2"

exit "$status"
