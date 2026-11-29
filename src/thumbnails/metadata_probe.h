#pragma once

#include "thumbnails/preview_metadata.h"

#include <cstdint>
#include <gio/gio.h>
#include <optional>
#include <string>

namespace luciole {
  // Worker-only source validation and bounded format providers. Missing information is omitted.
  MetadataFields probePreviewMetadata(const DirectoryEntry& entry, ThumbnailOptions options, GCancellable* cancel);
  MetadataFields parseMediaMetadata(std::string_view data);
  MetadataFields parsePdfMetadata(std::string_view data);

  // One bounded ffprobe walk: the columns' EntryMedia plus the presentation-only fields the preview panel formats.
  // Both adapters consume this extraction, so their stream selection and value bounds cannot drift.
  struct MediaProbe {
    EntryMedia facts;
    std::string container;
    std::string title;
    std::string date;
    std::string trackText;
    std::optional<double> fallbackDuration;
    std::optional<double> rotationDegrees;
    std::optional<std::uint64_t> frames;
    std::optional<std::uint64_t> audioSampleRate;
    std::optional<std::uint64_t> audioChannelCount;
    std::string audioChannelLayout;
    std::optional<std::uint64_t> audioBitsPerSample;
    std::optional<std::uint64_t> audioBitsPerSecond;
  };

  // Walks one bounded ffprobe JSON; malformed or oversized input answers an empty probe.
  MediaProbe parseMediaProbe(std::string_view data);

  // Formats the preview panel's rows from an extraction; freshly parsed and cached probes share it.
  MetadataFields mediaProbeFields(const MediaProbe& probe);

  // EXIF facts read from an open image descriptor: the orientation and the original photograph date. EXIF carries
  // no time zone, so the date is local time like the file's other dates.
  struct ExifFacts {
    std::optional<std::uint8_t> orientation;
    std::optional<std::uint64_t> dateSeconds;
  };

  // Reads at most the first 128 KiB; a file without JPEG EXIF answers nothing.
  ExifFacts readExifFacts(int fd);

  EntryMedia parseMediaFacts(std::string_view data);

  // Worker-only list-view column probe; missing information is omitted.
  EntryMedia probeEntryMediaFacts(const std::string& path, const std::string& contentType, GCancellable* cancel);
} // namespace luciole
