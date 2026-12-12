#pragma once

#include "CaptureMetadata.h"
#include "Exif.h"
#include "ExifValues.h"

DISABLE_COMPILER_WARNINGS
#include <QString>
RESTORE_COMPILER_WARNINGS

#include <cstdint>
#include <string_view>
#include <vector>

// Metadata as display text, in titled groups of rows
namespace ImageMetadata {

struct MetadataRow
{
	QString key;
	QString value;
	QString keyToolTip; // empty when the key needs none
};

struct MetadataGroup
{
	QString title;
	std::vector<MetadataRow> rows;
};

// Camera, Exposure, Capture and Location, in that order; groups without rows are left out
[[nodiscard]] std::vector<MetadataGroup> captureGroups(const CaptureMetadata& capture);
// One group per directory holding entries, titled by its name, such as "IFD0"; the rows by tag
[[nodiscard]] std::vector<MetadataGroup> exifGroups(const ExifTags& tags);

// The name name(code) gives, else the number
[[nodiscard]] QString exifCodeText(uint16_t code, std::string_view (*name)(uint16_t) noexcept);

// The value formats, public for the tests
[[nodiscard]] QString exposureTimeText(ExifRational seconds);
[[nodiscard]] QString fNumberText(double fNumber);
[[nodiscard]] QString lensSpecificationText(const LensSpecification& lens);
[[nodiscard]] QString exposureBiasText(ExifRational ev);
[[nodiscard]] QString exifValueText(const ExifValue& value);

} // namespace ImageMetadata
