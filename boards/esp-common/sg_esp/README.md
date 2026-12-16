<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# sg_esp

The ESP32 platform layer every ESP-IDF board shares, as one ESP-IDF component.
A board adds it with `set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../esp-common")` before `project()` and `PRIV_REQUIRES sg_esp` in its `main`.

| File | What it is |
|---|---|
| `storage.c`, `storage.h` | Everything the device keeps: one NVS namespace (`sg_store_*`) |
| `net.c`, `net.h` | Joining a network and setting the clock (`sg_net_*`) |
| `setup_ap.c`, `setup_ap.h` | The setup network and its form (`sg_setup_*`) |
| `hub_client.c`, `hub_client.h` | The HTTPS client to the hub service (`sg_hub_enroll`, `sg_hub_status`) |
| `wifi_pair.c`, `wifi_pair.h` | The saved network's name and password as one stored value (`sg_wifi_pair_*`) |
| `face_layout.c`, `face_layout.h` | Where the face is drawn |
| `hub_url.cmake` | The hub origin rule, checked when the project is configured |
| `Kconfig` | The options these files read: the hub origin, the time server, storage and the development options |

It needs the `sg_core` component, which the board provides.

## Tests

From this directory:

```sh
cmake -P tests/hub_url_test.cmake
cc -Wall -Wextra -Werror -I tests/stubs -I . tests/storage_keep_nvs_test.c storage.c -o /tmp/st && /tmp/st
cc -Wall -Wextra -Werror -DCONFIG_SG_DEV_KEEP_NVS=1 -I tests/stubs -I . tests/storage_keep_nvs_test.c storage.c -o /tmp/st && /tmp/st
```

The storage test runs `storage.c` against stand-in NVS headers (`tests/stubs`) that count every call: a release build erases an unreadable partition and erases on reset, and a build with `SG_DEV_KEEP_NVS` never touches the flash for either.
