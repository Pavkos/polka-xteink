#pragma once

/**
 * @file OtaUpdater.h
 * @brief Public interface and types for OtaUpdater.
 */

#include <functional>
#include <string>

class OtaUpdater {
  bool updateAvailable = false;
  std::string latestVersion;
  std::string otaUrl;
  size_t otaSize = 0;
  size_t processedSize = 0;
  size_t totalSize = 0;
  bool render = false;

 public:
  enum OtaUpdaterError {
    OK = 0,
    NO_UPDATE,
    HTTP_ERROR,
    JSON_PARSE_ERROR,
    UPDATE_OLDER_ERROR,
    INTERNAL_UPDATE_ERROR,
    OOM_ERROR,
    PACKAGE_ERROR,
  };

 private:
  OtaUpdaterError installPackage(const char* path, const char* expectedVersion);

 public:
  /** Return the size in bytes of the available OTA update asset. */
  size_t getOtaSize() const { return otaSize; }

  /** Return the number of bytes processed so far during an in-progress update. */
  size_t getProcessedSize() const { return processedSize; }

  /** Return the total size in bytes of the update currently being installed. */
  size_t getTotalSize() const { return totalSize; }

  /** Return whether progress should currently be rendered to the screen. */
  bool getRender() const { return render; }

  /** Construct an OtaUpdater with no update state. */
  OtaUpdater() = default;
  /** Check whether the latest known release version is newer than the running firmware. */
  bool isUpdateNewer() const;
  /** Return the version string of the latest release found. */
  const std::string& getLatestVersion() const;
  /** Check the Polka release channel synchronously, using the caller’s stack. */
  OtaUpdaterError checkForUpdate();
  /** Download and install the latest update over HTTPS. */
  OtaUpdaterError installUpdate();
  /** Install a firmware image read from the SD card. */
  OtaUpdaterError installUpdateFromSd(const char* firmwarePath);
};
