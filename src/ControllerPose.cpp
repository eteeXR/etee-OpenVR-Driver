#include "ControllerPose.h"

#include <queue>
#include <utility>
#include <algorithm>
#include <cctype>
#include <string>

#include <Windows.h>

#include "TrackerDiscovery.h"
#include "Util/DriverLog.h"
#include "Util/Quaternion.h"
#include "math.h"

#define _USE_MATH_DEFINES

namespace {
// Returns the lowercase executable filename (e.g. "hlvr.exe") for a process, or empty string on failure.
std::string GetProcessExecutableName(uint32_t pid) {
  if (pid == 0) return "";

  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (process == nullptr) return "";

  char path[MAX_PATH] = {0};
  DWORD pathSize = MAX_PATH;
  const bool gotPath = QueryFullProcessImageNameA(process, 0, path, &pathSize);
  CloseHandle(process);
  if (!gotPath) return "";

  std::string pathStr(path);
  const size_t lastSlash = pathStr.find_last_of("\\/");
  std::string fileName = lastSlash == std::string::npos ? pathStr : pathStr.substr(lastSlash + 1);
  std::transform(fileName.begin(), fileName.end(), fileName.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return fileName;
}

// New per-app pose offset profiles are added purely by editing default.vrsettings - no code changes
// needed. See the LoadAppOffsetProfiles() doc comment below for the settings schema.
const char* c_appOffsetSettingsSection = "etee_app_pose_offset_settings";
}  // namespace

// Manufacturer and device type for etee trackers
const char* c_eteeTrackerManufacturer = "TG0";  // Separate from the controller manufacturer
const char* c_eteeTrackerControllerType =
    "vive_tracker";  // The etee tracker is mimicking a vive_tracker (see input json file). The only way to differentiate them is with the manufaccturer value.
                     // When using the etee tracker as handed. the controller type doesnt seem to change (i.e. "etee_tracker_handed")

// The device type of third-party trackers changes to "_handed" when you set the role to a hand in Manage Trackers. However, the suffix is lost after SVR restart, so we
// need to have both device type versions for the filter.
// - Note 1: The "_handed" suffix is independent from the tracker role. Might be a bug on SVR or VIVE's side.
// - Note 2: The device type not being "_handed" will not affect the tracker hand assignment. The DiscoverTrackedDevice() function already incorporates a filter that
// differentiates between trackers with and without Manage Tracker > Hand roles.
// - Note 3: This does not interfere with non-hand tracking (e.g. body tracking, etc)
const char* c_viveTrackerControllerType = "vive_tracker";
const char* c_viveTrackerHandedControllerType = "vive_tracker_handed";
const char* c_viveUltimateTrackerControllerType = "vive_ultimate_tracker";

const char* c_viveTrackerManufacturer = "HTC";
const char* c_tundraTrackerManufacturer = "Tundra Labs";

const char* c_driverOffsetToggle = "etee_controller_offset";

ControllerPose::ControllerPose(VRPoseConfiguration configuration)
    : m_configuration(configuration),
      m_shadowTrackerId(-1),
      m_eteeTrackerConnected(false),
      m_eteeTrackerThruRole(false),  // Disable assignment of role through SVR Manage Trackers, use auto-hand-assignment
      m_state(){};

void ControllerPose::DiscoverTrackedDevice() {
  if (m_eteeTrackerConnected) return;

  vr::CVRSettingHelper settings_helper(vr::VRSettings());
  const std::string poseOffset = settings_helper.GetString(c_driverOffsetToggle, "tracker_pose");

  for (int32_t i = 1; i < vr::k_unMaxTrackedDeviceCount; i++) {
    vr::PropertyContainerHandle_t container = vr::VRProperties()->TrackedDeviceToPropertyContainer(i);

    std::string manufacturer = vr::VRProperties()->GetStringProperty(container, vr::ETrackedDeviceProperty::Prop_ManufacturerName_String);
    std::string deviceType = vr::VRProperties()->GetStringProperty(container, vr::ETrackedDeviceProperty::Prop_ControllerType_String);

    int32_t foundRole = vr::VRProperties()->GetInt32Property(container, vr::ETrackedDeviceProperty::Prop_ControllerRoleHint_Int32);

    if (manufacturer == c_deviceManufacturer) continue;  // make sure we're not targeting our own controller device
    if (foundRole != m_configuration.role) continue;     // make sure we're targeting the right role

    bool isRightHand = foundRole == vr::TrackedControllerRole_RightHand;
   
    // If it's an eteeTracker - will go through SetShadowEteeTracker function


    // If it's a third-party tracker
    if (manufacturer != c_eteeTrackerManufacturer && (deviceType == c_viveTrackerControllerType || deviceType == c_viveTrackerHandedControllerType || deviceType == c_viveUltimateTrackerControllerType)) {
      DriverLog(
          "Identified a %s 3rd-party tracker with handed role. Manufacturer: %s - Controller Type: %s",
          isRightHand ? "right" : "left",
          manufacturer.c_str(),
          deviceType.c_str());

      float newOffsetXPos = 0.0f, newOffsetYPos = 0.0f, newOffsetZPos = 0.0f;
      float newOffsetXRot = 0.0f, newOffsetYRot = 0.0f, newOffsetZRot = 0.0f;

      bool adaptorConnection = isRightHand ? m_adaptorConnRight : m_adaptorConnLeft;
      DriverLog("Adaptor Connection for %s hand: %s", isRightHand ? "right" : "left", adaptorConnection ? "true" : "false");

      // Identifying if it's a VIVE 2.0 or 3.0 tracker
      if (manufacturer == c_viveTrackerManufacturer) {
        if (poseOffset == "handle") {
          DriverLog("VIVE tracker (Basic Adaptor) offsets applied to controller rendermodel.");

          newOffsetXPos = vr::VRSettings()->GetFloat("vive_tracker_basic_adaptor_pose_settings", isRightHand ? "right_x_offset_position" : "left_x_offset_position");
          newOffsetYPos = vr::VRSettings()->GetFloat("vive_tracker_basic_adaptor_pose_settings", isRightHand ? "right_y_offset_position" : "left_y_offset_position");
          newOffsetZPos = vr::VRSettings()->GetFloat("vive_tracker_basic_adaptor_pose_settings", isRightHand ? "right_z_offset_position" : "left_z_offset_position");

          newOffsetXRot = vr::VRSettings()->GetFloat("vive_tracker_basic_adaptor_pose_settings", isRightHand ? "right_x_offset_rotation" : "left_x_offset_rotation");
          newOffsetYRot = vr::VRSettings()->GetFloat("vive_tracker_basic_adaptor_pose_settings", isRightHand ? "right_y_offset_rotation" : "left_y_offset_rotation");
          newOffsetZRot = vr::VRSettings()->GetFloat("vive_tracker_basic_adaptor_pose_settings", isRightHand ? "right_z_offset_rotation" : "left_z_offset_rotation");
        } else {
          DriverLog("VIVE tracker (Smart Adaptor) offsets applied to controller rendermodel.");

          newOffsetXPos = vr::VRSettings()->GetFloat("vive_tracker_smart_adaptor_pose_settings", "x_offset_position");
          newOffsetYPos = vr::VRSettings()->GetFloat("vive_tracker_smart_adaptor_pose_settings", "y_offset_position");
          newOffsetZPos = vr::VRSettings()->GetFloat("vive_tracker_smart_adaptor_pose_settings", "z_offset_position");

          newOffsetXRot = vr::VRSettings()->GetFloat("vive_tracker_smart_adaptor_pose_settings", "x_offset_rotation");
          newOffsetYRot = vr::VRSettings()->GetFloat("vive_tracker_smart_adaptor_pose_settings", "y_offset_rotation");
          newOffsetZRot = vr::VRSettings()->GetFloat("vive_tracker_smart_adaptor_pose_settings", "z_offset_rotation");
            
        }
      }

      // Identifying if it's a VIVE Ultimate Tracker
      if (deviceType == c_viveUltimateTrackerControllerType) {
          DriverLog("VIVE Ultimate Tracker (Smart Adaptor) offsets applied to controller rendermodel.");

          newOffsetXPos = vr::VRSettings()->GetFloat("vive_ultimate_tracker_smart_adaptor_pose_settings", "x_offset_position");
          newOffsetYPos = vr::VRSettings()->GetFloat("vive_ultimate_tracker_smart_adaptor_pose_settings", "y_offset_position");
          newOffsetZPos = vr::VRSettings()->GetFloat("vive_ultimate_tracker_smart_adaptor_pose_settings", "z_offset_position");

          newOffsetXRot = vr::VRSettings()->GetFloat("vive_ultimate_tracker_smart_adaptor_pose_settings", "x_offset_rotation");
          newOffsetYRot = vr::VRSettings()->GetFloat("vive_ultimate_tracker_smart_adaptor_pose_settings", "y_offset_rotation");
          newOffsetZRot = vr::VRSettings()->GetFloat("vive_ultimate_tracker_smart_adaptor_pose_settings", "z_offset_rotation");
      }

      // Identifying if it's a Tundra tracker
      else if (manufacturer == c_tundraTrackerManufacturer) {
        DriverLog("Adaptor Connection for %s hand: %s", isRightHand ? "right" : "left", adaptorConnection ? "true" : "false");
        if (poseOffset == "handle") {
          DriverLog("Tundra tracker (Smart Adaptor) offsets applied to controller rendermodel.");

          newOffsetXPos = vr::VRSettings()->GetFloat("tundra_tracker_smart_adaptor_pose_settings", "x_offset_position");
          newOffsetYPos = vr::VRSettings()->GetFloat("tundra_tracker_smart_adaptor_pose_settings", "y_offset_position");
          newOffsetZPos = vr::VRSettings()->GetFloat("tundra_tracker_smart_adaptor_pose_settings", "z_offset_position");

          newOffsetXRot = vr::VRSettings()->GetFloat("tundra_tracker_smart_adaptor_pose_settings", "x_offset_rotation");
          newOffsetYRot = vr::VRSettings()->GetFloat("tundra_tracker_smart_adaptor_pose_settings", "y_offset_rotation");
          newOffsetZRot = vr::VRSettings()->GetFloat("tundra_tracker_smart_adaptor_pose_settings", "z_offset_rotation");
        } else {
          DriverLog("Tundra tracker (Basic Adaptor) offsets applied to controller rendermodel.");

          newOffsetXPos = vr::VRSettings()->GetFloat("tundra_tracker_basic_adaptor_pose_settings", isRightHand ? "right_x_offset_position" : "left_x_offset_position");
          newOffsetYPos = vr::VRSettings()->GetFloat("tundra_tracker_basic_adaptor_pose_settings", isRightHand ? "right_y_offset_position" : "left_y_offset_position");
          newOffsetZPos = vr::VRSettings()->GetFloat("tundra_tracker_basic_adaptor_pose_settings", isRightHand ? "right_z_offset_position" : "left_z_offset_position");

          newOffsetXRot = vr::VRSettings()->GetFloat("tundra_tracker_basic_adaptor_pose_settings", isRightHand ? "right_x_offset_rotation" : "left_x_offset_rotation");
          newOffsetYRot = vr::VRSettings()->GetFloat("tundra_tracker_basic_adaptor_pose_settings", isRightHand ? "right_y_offset_rotation" : "left_y_offset_rotation");
          newOffsetZRot = vr::VRSettings()->GetFloat("tundra_tracker_basic_adaptor_pose_settings", isRightHand ? "right_z_offset_rotation" : "left_z_offset_rotation");
        }
      }

      m_configuration.offsetVector = {newOffsetXPos, newOffsetYPos, newOffsetZPos};
      m_configuration.angleOffsetQuaternion = EulerToQuaternion(DegToRad(newOffsetXRot), DegToRad(newOffsetYRot), DegToRad(newOffsetZRot));
      m_trackerIsEteeTracker = false;
      m_eteeTrackerThruRole = true;
    }

    m_shadowTrackerId = i;
    DriverLog(
        "Found a tracked device to use for positioning, id: %i, manufacturer: %s, device type: %s, role: %i", i, manufacturer.c_str(), deviceType.c_str(), foundRole);
  }
};

bool ControllerPose::TryGetTrackerPose(vr::TrackedDevicePose_t& trackerPose) {
  // Use one snapshot so a concurrent tracker assignment cannot change the index after validation.
  const int trackerId = m_shadowTrackerId.load();
  if (trackerId < 0 || trackerId >= static_cast<int>(vr::k_unMaxTrackedDeviceCount)) return false;

  vr::TrackedDevicePose_t trackedDevicePoses[vr::k_unMaxTrackedDeviceCount];
  vr::VRServerDriverHost()->GetRawTrackedDevicePoses(0, trackedDevicePoses, vr::k_unMaxTrackedDeviceCount);
  trackerPose = trackedDevicePoses[trackerId];
  return true;
}

vr::DriverPose_t ControllerPose::GetStatusPose() {
  vr::DriverPose_t pose = {0};
  pose.deviceIsConnected = m_state != VRControllerState::disconnected;
  pose.poseIsValid = false;
  pose.result = vr::ETrackingResult::TrackingResult_Uninitialized;
  return pose;
}

vr::DriverPose_t ControllerPose::UpdatePose() {
  vr::DriverPose_t pose = {0};
  pose.qDriverFromHeadRotation.w = 1;
  pose.qWorldFromDriverRotation.w = 1;

  vr::TrackedDevicePose_t trackerPose{};
  if (!TryGetTrackerPose(trackerPose)) {
    DiscoverTrackedDevice();

    return GetStatusPose();
  }
   
  if (m_state != VRControllerState::streaming || m_state == VRControllerState::disconnected ||
      (!m_eteeTrackerConnected && m_trackerIsEteeTracker && !m_eteeTrackerThruRole))
    return GetStatusPose(); 

  pose.deviceIsConnected = m_state != VRControllerState::disconnected;
  pose.poseIsValid = trackerPose.bPoseIsValid;
  pose.result = vr::TrackingResult_Running_OK;

  vr::HmdVector3_t trackerPosition = GetPosition(trackerPose.mDeviceToAbsoluteTracking);
  vr::HmdQuaternion_t trackerRotation = GetRotation(trackerPose.mDeviceToAbsoluteTracking);

  vr::HmdQuaternion_t trackerToWorld = {1.0, 0.0, 0.0, 0.0};
  if (m_trackerIsEteeTracker) { // for some reason the etee trackers aren't correctly aligned to steamvr coordinates - they're 90 degrees off
    trackerToWorld = EulerToQuaternion(DegToRad(90.0), DegToRad(0.0), DegToRad(0.0));
  }
   
  const vr::HmdVector3_t controllerPosition = trackerPosition + (m_configuration.offsetVector * -trackerToWorld * trackerRotation);
  const vr::HmdQuaternion_t controllerRotation = trackerRotation * m_configuration.angleOffsetQuaternion;

  vr::HmdVector3_t finalPosition = controllerPosition;
  vr::HmdQuaternion_t finalRotation = controllerRotation;

  bool appOffsetEnabled;
  vr::HmdVector3_t appOffsetVector;
  vr::HmdQuaternion_t appAngleOffsetQuaternion;
  {
    std::lock_guard<std::mutex> lock(m_appOffsetMutex);
    appOffsetEnabled = m_activeAppOffsetEnabled;
    appOffsetVector = m_activeAppOffsetVector;
    appAngleOffsetQuaternion = m_activeAppAngleOffsetQuaternion;
  }

  // Compensates a known per-game hand-anchoring offset; no-op unless a matching profile is armed (see
  // LoadAppOffsetProfiles), and suppressed while the dashboard is open so the rendermodel shows the
  // controller's true position there instead of the in-game compensated one.
  if (appOffsetEnabled && !m_dashboardVisible) {
    finalPosition = finalPosition + (appOffsetVector * -trackerToWorld * finalRotation);
    finalRotation = finalRotation * appAngleOffsetQuaternion;
  }

  pose.vecPosition[0] = finalPosition.v[0];
  pose.vecPosition[1] = finalPosition.v[1];
  pose.vecPosition[2] = finalPosition.v[2];

  pose.qRotation = finalRotation;

  const vr::HmdVector3_t& trackerVelocity = trackerPose.vVelocity;
  pose.vecVelocity[0] = trackerVelocity.v[0];
  pose.vecVelocity[1] = trackerVelocity.v[1];
  pose.vecVelocity[2] = trackerVelocity.v[2];

  return pose;
}

void ControllerPose::SetDeviceState(VRControllerState state) {
  m_state = state;
}

void ControllerPose::SetEteeTrackerIsConnected(bool eteeTrackerConnected) {
  DriverLog(
      "eteeController reported eteeTracker was %s from %s hand.",
      eteeTrackerConnected ? "connected" : "disconnected",
      m_configuration.role == vr::TrackedControllerRole_LeftHand ? "left" : "right");

  // Commented out to disable the controller rendermodel from detaching from the tracker when tracker_connection is false.
  // m_eteeTrackerConnected = eteeTrackerConnected;
}

void ControllerPose::SetAdaptorIsConnected(bool adaptorConnected, bool isRight) {
  DriverLog(
      "eteeController reported eteeAdaptor (Smart) was %s for %s hand.",
      adaptorConnected ? "connected" : "disconnected", isRight ? "right" : "left");

  if (isRight) {
    m_adaptorConnRight = adaptorConnected;
  } else {
    m_adaptorConnLeft = adaptorConnected;
  }
}

void ControllerPose::OnSceneApplicationChanged(uint32_t pid) {
  if (!m_appOffsetProfilesLoaded) LoadAppOffsetProfiles();

  const std::string processName = GetProcessExecutableName(pid);
  AppPoseOffsetProfile selectedProfile;

  for (const AppPoseOffsetProfile& profile : m_appOffsetProfiles) {
    if (profile.enabled && profile.processName == processName) {
      selectedProfile = profile;
      break;
    }
  }

  bool wasEnabled;
  {
    std::lock_guard<std::mutex> lock(m_appOffsetMutex);
    wasEnabled = m_activeAppOffsetEnabled;
    m_activeAppOffsetEnabled = selectedProfile.enabled;
    m_activeAppOffsetVector = selectedProfile.offsetVector;
    m_activeAppAngleOffsetQuaternion = selectedProfile.angleOffsetQuaternion;
  }

  if (selectedProfile.enabled != wasEnabled) {
    DriverLog(
        "Per-app pose offset %s for process '%s'",
        selectedProfile.enabled ? "armed" : "disarmed",
        processName.c_str());
  }
}

void ControllerPose::SetDashboardVisible(bool visible) {
  m_dashboardVisible = visible;
}

// Loads per-app pose offset profiles from the etee_app_pose_offset_settings section of
// default.vrsettings. JSON has no comment syntax, so the schema is documented here instead - this is
// the only place a future developer needs to look to add a new game.
//
// Keys (N = 0, 1, 2, ... up to profile_count - 1):
//   profile_count            (int)    total number of profileN_* blocks defined below
//   profileN_process_name    (string) lowercase exe name of the game, e.g. hlvr.exe
//   profileN_enabled         (bool)   master switch for this profile; false = always inert
//   profileN_{right,left}_{x,y,z}_offset_position (float, metres) additive position offset
//   profileN_{right,left}_{x,y,z}_offset_rotation (float, degrees) additive rotation offset
//
// Example: to add a profile for a game whose exe is example.exe, bump profile_count and add a
// profile1_process_name: example.exe block (plus enabled/offset keys) alongside profile0.
void ControllerPose::LoadAppOffsetProfiles() {
  m_appOffsetProfilesLoaded = true;
  const bool isRightHand = m_configuration.role == vr::TrackedControllerRole_RightHand;
  vr::CVRSettingHelper settingsHelper(vr::VRSettings());

  const int32_t profileCount = vr::VRSettings()->GetInt32(c_appOffsetSettingsSection, "profile_count");
  for (int32_t i = 0; i < profileCount; i++) {
    const std::string prefix = "profile" + std::to_string(i) + "_";

    std::string processName = settingsHelper.GetString(c_appOffsetSettingsSection, prefix + "process_name");
    if (processName.empty()) continue;
    std::transform(processName.begin(), processName.end(), processName.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    AppPoseOffsetProfile profile;
    profile.processName = processName;
    profile.enabled = vr::VRSettings()->GetBool(c_appOffsetSettingsSection, (prefix + "enabled").c_str());

    const std::string handPrefix = prefix + (isRightHand ? "right_" : "left_");
    const float xPos = vr::VRSettings()->GetFloat(c_appOffsetSettingsSection, (handPrefix + "x_offset_position").c_str());
    const float yPos = vr::VRSettings()->GetFloat(c_appOffsetSettingsSection, (handPrefix + "y_offset_position").c_str());
    const float zPos = vr::VRSettings()->GetFloat(c_appOffsetSettingsSection, (handPrefix + "z_offset_position").c_str());
    profile.offsetVector = {xPos, yPos, zPos};

    const float xRot = vr::VRSettings()->GetFloat(c_appOffsetSettingsSection, (handPrefix + "x_offset_rotation").c_str());
    const float yRot = vr::VRSettings()->GetFloat(c_appOffsetSettingsSection, (handPrefix + "y_offset_rotation").c_str());
    const float zRot = vr::VRSettings()->GetFloat(c_appOffsetSettingsSection, (handPrefix + "z_offset_rotation").c_str());
    profile.angleOffsetQuaternion = EulerToQuaternion(DegToRad(xRot), DegToRad(yRot), DegToRad(zRot));

    DriverLog("Loaded per-app pose offset profile for process '%s' (enabled=%s)", profile.processName.c_str(), profile.enabled ? "true" : "false");
    m_appOffsetProfiles.push_back(profile);
  }
}

void ControllerPose::SetShadowEteeTracker(short deviceId, bool isRightHand) {
  // Commented out to allow an etee tracker to replace a 3DP tracker hand role as long as the new etee tracker physically connects to the controller. This works even if
  // the 3DPT is ON.
  /*
  if (m_eteeTrackerThruRole) {
    DriverLog("eteeTracker discovered, but not updating as eteeTracker has role set. Remove role and restart.");
    return;
  };
  */

  // Commented out to disable the controller rendermodel from detaching from the tracker when tracker_connection is false.
  /*
  if (m_eteeTrackerConnected && m_shadowTrackerId > 0) {
    DriverLog("eteeTracker is already connected!");
    return;
  }
  */

  if (m_eteeTrackerConnected == deviceId) return;

  DriverLog("Setting pose to that of connected etee tracker with id: %i and hand: %s", deviceId, isRightHand ? "right" : "left");
  float newOffsetXPos, newOffsetYPos, newOffsetZPos = 0.0f;
  float newOffsetXRot, newOffsetYRot, newOffsetZRot = 0.0f;
  DriverLog("Identified a handed etee tracker! Hand: %s Setting controller to use corresponding tracker but will be overridden if tracker connects to a controller",isRightHand ? "right" : "left");

  bool adaptorConnection = isRightHand ? m_adaptorConnRight : m_adaptorConnLeft;

  const char* c_driverOffsetToggle = "etee_controller_offset";
  vr::CVRSettingHelper settings_helper(vr::VRSettings());
  const std::string poseOffset = settings_helper.GetString(c_driverOffsetToggle, "tracker_pose");

  DebugDriverLog("Offsets applied: %s", isRightHand ? "right_x_offset_position" : "left_x_offset_position");
  DebugDriverLog("Backhand position is: %s", poseOffset);

  // If using back of hand tracker position
  if (poseOffset == "backhand") {
    newOffsetXPos = vr::VRSettings()->GetFloat("etee_back_tracker_pose_settings", isRightHand ? "right_x_offset_position" : "left_x_offset_position");
    newOffsetYPos = vr::VRSettings()->GetFloat("etee_back_tracker_pose_settings", isRightHand ? "right_y_offset_position" : "left_y_offset_position");
    newOffsetZPos = vr::VRSettings()->GetFloat("etee_back_tracker_pose_settings", isRightHand ? "right_z_offset_position" : "left_z_offset_position");

    newOffsetXRot = vr::VRSettings()->GetFloat("etee_back_tracker_pose_settings", isRightHand ? "right_x_offset_rotation" : "left_x_offset_rotation");
    newOffsetYRot = vr::VRSettings()->GetFloat("etee_back_tracker_pose_settings", isRightHand ? "right_y_offset_rotation" : "left_y_offset_rotation");
    newOffsetZRot = vr::VRSettings()->GetFloat("etee_back_tracker_pose_settings", isRightHand ? "right_z_offset_rotation" : "left_z_offset_rotation");

  }
  // If using handle tracker position
  else { 
    newOffsetXPos = vr::VRSettings()->GetFloat("etee_tracker_pose_settings", isRightHand ? "right_x_offset_position" : "left_x_offset_position");
    newOffsetYPos = vr::VRSettings()->GetFloat("etee_tracker_pose_settings", isRightHand ? "right_y_offset_position" : "left_y_offset_position");
    newOffsetZPos = vr::VRSettings()->GetFloat("etee_tracker_pose_settings", isRightHand ? "right_z_offset_position" : "left_z_offset_position");

    newOffsetXRot = vr::VRSettings()->GetFloat("etee_tracker_pose_settings", isRightHand ? "right_x_offset_rotation" : "left_x_offset_rotation");
    newOffsetYRot = vr::VRSettings()->GetFloat("etee_tracker_pose_settings", isRightHand ? "right_y_offset_rotation" : "left_y_offset_rotation");
    newOffsetZRot = vr::VRSettings()->GetFloat("etee_tracker_pose_settings", isRightHand ? "right_z_offset_rotation" : "left_z_offset_rotation");
  }
  m_configuration.offsetVector = {newOffsetXPos, newOffsetYPos, newOffsetZPos};
  m_configuration.angleOffsetQuaternion = EulerToQuaternion(DegToRad(newOffsetXRot), DegToRad(newOffsetYRot), DegToRad(newOffsetZRot));
  m_trackerIsEteeTracker = true;
  m_eteeTrackerThruRole = false;
  m_shadowTrackerId = deviceId;
  m_eteeTrackerConnected = true;
}
