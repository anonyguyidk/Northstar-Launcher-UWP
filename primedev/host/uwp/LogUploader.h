#pragma once

#include "LogUploadPolicy.h"

#include <optional>
#include <string_view>

#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER

namespace northstar::uwp
{
	// Starts a new in-memory launch summary. Full diagnostic lines continue to be
	// persisted independently by WriteStartupTrace before breadcrumbs are recorded.
	void BeginDiagnosticSession(bool coldLaunch, std::optional<uint64_t> previousTotalMs = std::nullopt) noexcept;
	void RecordDiagnosticBreadcrumb(std::string_view stage, std::string_view detail = {}) noexcept;
	void CompleteDiagnosticSession() noexcept;

	// Returns immediately. The worker first persists a compact JSON payload in
	// LocalState, then uploads in the background with a four-second request cap.
	// Missing configuration and all network/HTTP errors leave the payload queued.
	void StartBackgroundLogUpload(LogUploadSettings settings) noexcept;
} // namespace northstar::uwp

#endif // NORTHSTAR_UWP_STORAGE_APPCONTAINER
