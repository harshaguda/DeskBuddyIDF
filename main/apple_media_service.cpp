#include "apple_media_service.h"
#include "esp_bt_device.h"
#include "esp_gatt_common_api.h"
#include "esp_log.h"
#include <string.h>

#define TAG "AMS"

// UUIDs
static uint8_t ams_service_uuid128[] = {0xdc, 0xf8, 0x55, 0xad, 0x02, 0xc5,
                                        0xf4, 0x8e, 0x3a, 0x43, 0x36, 0x0f,
                                        0x2b, 0x50, 0xd3, 0x89};
static uint8_t ams_remote_command_uuid128[] = {
    0xc2, 0x51, 0xca, 0xf7, 0x56, 0x0e, 0xdf, 0xb8,
    0x8a, 0x4a, 0xb1, 0x57, 0xd8, 0x81, 0x3c, 0x9b};
static uint8_t ams_entity_update_uuid128[] = {
    0x02, 0xc1, 0x96, 0xba, 0x92, 0xbb, 0x0c, 0x9a,
    0x1f, 0x41, 0x8d, 0x80, 0xce, 0xab, 0x7c, 0x2f};
static uint8_t ams_entity_attribute_uuid128[] = {
    0xd7, 0xd5, 0xbb, 0x70, 0xa8, 0xa3, 0xab, 0xa6,
    0xd8, 0x46, 0xab, 0x23, 0x8c, 0xf3, 0xb2, 0xc6};

// Constants
#define EntityIDPlayer 0
#define EntityIDQueue 1
#define EntityIDTrack 2

#define PlayerAttributeIDName 0
#define PlayerAttributeIDPlaybackInfo 1
#define PlayerAttributeIDVolume 2

#define QueueAttributeIDIndex 0
#define QueueAttributeIDCount 1
#define QueueAttributeIDShuffleMode 2
#define QueueAttributeIDRepeatMode 3

#define TrackAttributeIDArtist 0
#define TrackAttributeIDAlbum 1
#define TrackAttributeIDTitle 2
#define TrackAttributeIDDuration 3

namespace AppleMediaService {

namespace {
NotificationCb gCallback;
NotificationLevel gNotificationLevel;
MediaInformation gMediaInformation;

esp_gatt_if_t g_gattc_if = ESP_GATT_IF_NONE;
uint16_t g_conn_id = 0;

uint16_t g_remote_command_handle = 0;
uint16_t g_entity_update_handle = 0;
uint16_t g_entity_attribute_handle = 0;

bool g_is_initialized = false;
} // namespace

void MediaInformation::dump() const {
  ESP_LOGI(TAG, "player: %s", mPlayerName.c_str());
  ESP_LOGI(TAG, "playback state: %d, rate: %f, elapsed: %f, volume: %f",
           (int)mPlaybackState, mPlaybackRate, mElapsedTime, mVolume);
  ESP_LOGI(TAG, "queue index: %d, count: %d, shuffle: %d, repeat: %d",
           mQueueIndex, mQueueCount, (int)mShuffleMode, (int)mRepeatMode);
  ESP_LOGI(TAG, "artist: %s", mArtist.c_str());
  ESP_LOGI(TAG, "album: %s", mAlbum.c_str());
  ESP_LOGI(TAG, "title: %s", mTitle.c_str());
  ESP_LOGI(TAG, "duration: %f", mDuration);
}

void RegisterForNotifications(const NotificationCb &callback,
                              NotificationLevel level) {
  ESP_LOGI(TAG, "Registering for AMS notifications, level=%d", (int)level);
  gCallback = callback;
  gNotificationLevel = level;
}

const MediaInformation &GetMediaInformation() { return gMediaInformation; }

void Init(esp_gatt_if_t gattc_if, uint16_t conn_id) {
  g_gattc_if = gattc_if;
  g_conn_id = conn_id;
  g_remote_command_handle = 0;
  g_entity_update_handle = 0;
  g_entity_attribute_handle = 0;
  g_is_initialized = false;
}

bool IsServiceUUID(esp_bt_uuid_t *uuid) {
  if (uuid->len == ESP_UUID_LEN_128) {
    if (memcmp(uuid->uuid.uuid128, ams_service_uuid128, 16) == 0) {
      ESP_LOGI(TAG, "AMS service UUID matched");
      return true;
    }
  }
  ESP_LOGI(TAG, "AMS service UUID not matched");
  return false;
}

void OnSearchComplete(esp_gatt_if_t gattc_if, uint16_t conn_id) {
  ESP_LOGI(TAG,
           "OnSearchComplete called - starting AMS characteristic discovery");
  uint16_t count = 0;
  esp_gatt_status_t status = esp_ble_gattc_get_attr_count(
      gattc_if, conn_id, ESP_GATT_DB_CHARACTERISTIC, 0, 0xFFFF, 0, &count);

  if (status != ESP_GATT_OK || count == 0) {
    ESP_LOGE(TAG, "No characteristics found - status: %d, count: %d", status,
             count);
    return;
  }

  ESP_LOGI(
      TAG,
      "Found %d total characteristics, searching for AMS characteristics...",
      count);

  esp_gattc_char_elem_t *char_elem_result =
      (esp_gattc_char_elem_t *)malloc(sizeof(esp_gattc_char_elem_t) * count);
  if (!char_elem_result) {
    ESP_LOGE(TAG, "No memory for char elem");
    return;
  }

  status = esp_ble_gattc_get_all_char(gattc_if, conn_id, 0, 0xFFFF,
                                      char_elem_result, &count, 0);
  if (status != ESP_GATT_OK) {
    ESP_LOGE(TAG, "Get all char failed");
    free(char_elem_result);
    return;
  }

  for (int i = 0; i < count; i++) {
    ESP_LOGE(TAG, "Checking char index %d, handle %d, uuid len %d", i,
             char_elem_result[i].char_handle, char_elem_result[i].uuid.len);
    if (char_elem_result[i].uuid.len == ESP_UUID_LEN_128) {
      if (memcmp(char_elem_result[i].uuid.uuid.uuid128,
                 ams_remote_command_uuid128, 16) == 0) {
        g_remote_command_handle = char_elem_result[i].char_handle;
        ESP_LOGI(TAG, "Found Remote Command Handle: %d",
                 g_remote_command_handle);
      } else if (memcmp(char_elem_result[i].uuid.uuid.uuid128,
                        ams_entity_update_uuid128, 16) == 0) {
        g_entity_update_handle = char_elem_result[i].char_handle;
        ESP_LOGI(TAG, "Found Entity Update Handle: %d", g_entity_update_handle);
        esp_ble_gattc_register_for_notify(
            gattc_if, *(esp_bd_addr_t *)esp_bt_dev_get_address(),
            g_entity_update_handle);
      } else if (memcmp(char_elem_result[i].uuid.uuid.uuid128,
                        ams_entity_attribute_uuid128, 16) == 0) {
        g_entity_attribute_handle = char_elem_result[i].char_handle;
        ESP_LOGI(TAG, "Found Entity Attribute Handle: %d",
                 g_entity_attribute_handle);
      }
    }
  }
  free(char_elem_result);

  // Check if AMS handles were found
  ESP_LOGI(TAG, "AMS discovery complete:");
  ESP_LOGI(TAG, "  Remote Command Handle: %d", g_remote_command_handle);
  ESP_LOGI(TAG, "  Entity Update Handle: %d", g_entity_update_handle);
  ESP_LOGI(TAG, "  Entity Attribute Handle: %d", g_entity_attribute_handle);

  // Check if all required handles were found
  if (g_remote_command_handle != 0 && g_entity_update_handle != 0 &&
      g_entity_attribute_handle != 0) {
    g_is_initialized = true;
    ESP_LOGI(
        TAG,
        "✓ AMS SUCCESSFULLY INITIALIZED - All characteristic handles found!");
  } else {
    g_is_initialized = false;
    ESP_LOGW(TAG, "✗ AMS INITIALIZATION INCOMPLETE - Some handles missing");
  }

  // Subscribe to updates if handle found
  if (g_entity_update_handle != 0) {
    ESP_LOGI(TAG, "Subscribing to AMS updates...");
    // We need to enable notifications (CCCD) - this is usually done by
    // registering for notify and handling write_descr The ble_manager should
    // handle the CCCD write in the REG_FOR_NOTIFY event
  } else {
    ESP_LOGI(TAG, "AMS Entity Update Handle NOT FOUND!");
  }
}

void OnNotification(esp_ble_gattc_cb_param_t *param) {
  if (param->notify.handle != g_entity_update_handle) {
    ESP_LOGW(TAG, "Received notification for unknown handle: %d (expected: %d)",
             param->notify.handle, g_entity_update_handle);
    return;
  }

  uint8_t *data = param->notify.value;
  uint16_t length = param->notify.value_len;

  bool notify = gNotificationLevel == NotificationLevel::All;
  if (length < 3) {
    ESP_LOGE(TAG, "entity_update notification less than 3 bytes");
    return;
  }
  ESP_LOGI(
      TAG,
      "Received AMS notification: len=%d, entity=%d, attr=%d, value='%.*s'",
      length, data[0], data[1], length - 3, data + 3);

  uint8_t entity_id = data[0];
  uint8_t attribute_id = data[1];
  // uint8_t flags = data[2]; // Unused
  std::string value(reinterpret_cast<char *>(data) + 3, length - 3);

  switch (entity_id) {
  case EntityIDPlayer:
    switch (attribute_id) {
    case PlayerAttributeIDName:
      gMediaInformation.mPlayerName = value;
      break;
    case PlayerAttributeIDPlaybackInfo: {
      // "State,Rate,Elapsed"
      char *str = strdup(value.c_str());
      char *ptr = str;
      char *token = strsep(&ptr, ",");
      if (token)
        gMediaInformation.mPlaybackState =
            static_cast<MediaInformation::PlaybackState>(atoi(token));

      token = strsep(&ptr, ",");
      if (token)
        gMediaInformation.mPlaybackRate = atof(token);

      token = strsep(&ptr, ",");
      if (token)
        gMediaInformation.mElapsedTime = atof(token);

      free(str);
      break;
    }
    case PlayerAttributeIDVolume:
      gMediaInformation.mVolume = atof(value.c_str());
      break;
    }
    break;

  case EntityIDQueue:
    switch (attribute_id) {
    case QueueAttributeIDIndex:
      gMediaInformation.mQueueIndex = atoi(value.c_str());
      break;
    case QueueAttributeIDCount:
      gMediaInformation.mQueueCount = atoi(value.c_str());
      break;
    case QueueAttributeIDShuffleMode:
      notify = true;
      gMediaInformation.mShuffleMode =
          static_cast<MediaInformation::ShuffleMode>(atoi(value.c_str()));
      break;
    case QueueAttributeIDRepeatMode:
      notify = true;
      gMediaInformation.mRepeatMode =
          static_cast<MediaInformation::RepeatMode>(atoi(value.c_str()));
      break;
    }
    break;

  case EntityIDTrack:
    switch (attribute_id) {
    case TrackAttributeIDArtist:
      gMediaInformation.mArtist = value;
      notify = true;
      break;
    case TrackAttributeIDAlbum:
      gMediaInformation.mAlbum = value;
      break;
    case TrackAttributeIDTitle:
      gMediaInformation.mTitle = value;
      notify = true;
      break;
    case TrackAttributeIDDuration:
      gMediaInformation.mDuration = atof(value.c_str());
      break;
    }
    break;
  }

  if (notify && gCallback) {
    gCallback();
  }
}

void setRemoteCommandValue(uint8_t commandID) {
  if (g_remote_command_handle != 0 && g_gattc_if != ESP_GATT_IF_NONE) {
    esp_ble_gattc_write_char(g_gattc_if, g_conn_id, g_remote_command_handle,
                             sizeof(commandID), &commandID,
                             ESP_GATT_WRITE_TYPE_RSP, ESP_GATT_AUTH_REQ_NONE);
  } else {
    ESP_LOGE(TAG, "Remote command characteristic not initialized");
  }
}

uint16_t GetEntityUpdateHandle() { return g_entity_update_handle; }

bool IsInitialized() { return g_is_initialized; }

} // namespace AppleMediaService