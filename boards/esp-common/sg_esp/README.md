<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# sg_esp

The ESP32 platform layer every ESP-IDF board shares, as one ESP-IDF component.
A board adds it with `set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../esp-common")` before `project()` and `PRIV_REQUIRES sg_esp` in its `main`.

| File | What it is |
|---|---|
| `storage.c`, `storage.h` | Everything the device keeps: one NVS namespace (`sg_store_*`) |
| `net.c`, `net.h` | Joining a network and setting the clock (`sg_net_*`) |
| `setup_ap.c`, `setup_ap.h` | The setup network and its form (`sg_setup_*`) |
| `hub_client.c`, `hub_client.h` | The HTTPS client to the hub service (`sg_hub_enroll`, `sg_hub_status`, `sg_hub_views`) |
| `known_networks.c`, `known_networks.h` | The last five networks joined, kept in storage and handed to the network layer (`sg_known_*`) |
| `wifi_list.c`, `wifi_list.h` | Their order, stored form and whose turn it is to be tried (`sg_wifi_list_*`, `sg_wifi_turn_*`) |
| `wifi_pair.c`, `wifi_pair.h` | One network's name and password as one stored value (`sg_wifi_pair_*`) |
| `face_layout.c`, `face_layout.h` | Where the face is drawn |
| `hub_url.cmake` | The hub origin rule, checked when the project is configured |
| `Kconfig` | The options these files read: the hub origin, the time server, storage and the development options |

It needs the `sg_core` component, the core built as an ESP-IDF component, beside it in [`../sg_core`](../sg_core/): the same `EXTRA_COMPONENT_DIRS` line brings both.

## Tests

From this directory:

```sh
cmake -P tests/hub_url_test.cmake
cc -Wall -Wextra -Werror -I tests/stubs -I . tests/storage_keep_nvs_test.c storage.c -o /tmp/st && /tmp/st
cc -Wall -Wextra -Werror -DCONFIG_SG_DEV_KEEP_NVS=1 -I tests/stubs -I . tests/storage_keep_nvs_test.c storage.c -o /tmp/st && /tmp/st
cc -Wall -Wextra -Werror -DCONFIG_SG_HUB_URL='"https://hub.example.invalid"' -I tests/stubs -I . -I ../../../core/include -I ../../../core/third_party/monocypher tests/hub_client_test.c hub_client.c ../../../core/src/*.c ../../../core/third_party/monocypher/monocypher.c ../../../core/third_party/monocypher/monocypher-ed25519.c -lm -o /tmp/hc && /tmp/hc
```

The storage test runs `storage.c` against stand-in NVS headers (`tests/stubs`) that count every call: a release build erases an unreadable partition and erases on reset, and a build with `SG_DEV_KEEP_NVS` never touches the flash for either.
The hub client test runs `hub_client.c` against a stand-in HTTP client (`tests/stubs`) that plays one scripted answer.
It checks that the views request is signed as the status request on its own path, that every status the hub service answers is passed on, that a reply not received whole is no answer, and that a body past `SG_HUBVIEWS_BODY_MAX` arrives one byte longer and is refused whole.
On a fake clock it checks that no step of the views request is given more than is left of `SG_HUBVIEWS_TIMEOUT_S`, and that an answer not complete within it is no answer.
That bounds the outcome, not how long the call takes: in ESP-IDF a slow peer, the name lookup and the secure channel can hold it longer, so the board's worker owns the hard bound.
It cannot check the secure channel or real network timing: those are the device run's.
