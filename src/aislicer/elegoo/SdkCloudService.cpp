// SPDX-License-Identifier: AGPL-3.0-only
// CloudService over Elegoo's elegoo-link SDK (Apache-2.0, deps/elegoolink), as ElegooSlicer drives it
// (src/slic3r/Utils/Elegoo/ElegooLink.cpp there): HTTP credentials from the sign-in page, the cloud
// printer list, upload to Elegoo's storage, then start over Agora RTM. Without the SDK
// (AISLICER_ELEGOO_CLOUD off) every call throws CloudError not_built.
#include "ElegooCloud.hpp"

#include "../Cc2Lan.hpp"
#include "../PrinterLogic.hpp"
#include "CloudAccount.hpp"
#include "CloudService.hpp"

#include <nlohmann/json.hpp>

#include <memory>
#include <string>

#ifdef AISLICER_ELEGOO_CLOUD
#include <elegoolink/elegoo_link.h>
#include <elegoolink/types/cloud.h>
#include <elegoolink/types/event.h>
#include <elegoolink/types/printer.h>

#include <boost/log/trivial.hpp>

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>
#endif

namespace Slic3r::AISlicer::elegoo {

#ifdef AISLICER_ELEGOO_CLOUD

namespace {

elink::ElegooLink& link() { return elink::ElegooLink::getInstance(); }

template<class Result> void check(const Result& r)
{
    if (!r.isSuccess())
        throw CloudError(static_cast<int>(r.code), r.message);
}

elink::HttpCredential to_sdk(const Credential& c)
{
    return {c.user_id, c.access_token, c.refresh_token, c.access_expires_ms, c.refresh_expires_ms};
}

const char* state_name(elink::PrinterState s)
{
    switch (s) {
    case elink::PrinterState::OFFLINE: return "offline";
    case elink::PrinterState::IDLE: return "idle";
    case elink::PrinterState::PRINTING: return "printing";
    case elink::PrinterState::FILE_TRANSFERRING: return "receiving_file";
    case elink::PrinterState::PREHEATING: return "preheating";
    case elink::PrinterState::AUTO_LEVELING: return "leveling";
    case elink::PrinterState::HOMING: return "homing";
    case elink::PrinterState::UPDATING: return "updating";
    case elink::PrinterState::EMERGENCY_STOP: return "emergency_stop";
    case elink::PrinterState::EXCEPTION: return "error";
    case elink::PrinterState::UNKNOWN: return "unknown";
    default: return "busy";
    }
}

class SdkCloudService : public CloudService
{
public:
    explicit SdkCloudService(const SdkConfig& cfg)
    {
        elink::ElegooLink::Config config;
        // The SDK's own log would carry ids and URLs AISlicer cannot scrub; it stays off.
        config.log.logLevel         = 6;
        config.log.logEnableConsole = false;
        config.log.logEnableFile    = false;
        config.cloud.region         = cfg.region; // "US" or "CN", as ElegooSlicer passes it
        config.cloud.baseApiUrl     = api_url(cfg.region);
        config.cloud.caCertPath     = cfg.ca_cert_path;
        config.cloud.userAgent      = cfg.user_agent;
        config.cloud.rtmLogPath     = cfg.rtm_log_path; // Agora's log, in the owner-only folder: it may hold ids
        m_ok                        = link().initialize(config);
        if (!m_ok) {
            BOOST_LOG_TRIVIAL(error) << "AISlicer: the Elegoo SDK did not initialize";
            return;
        }
        if (cfg.on_signed_out_elsewhere)
            link().subscribeEvent<elink::LoggedInElsewhereEvent>(
                [callback = cfg.on_signed_out_elsewhere](const std::shared_ptr<elink::LoggedInElsewhereEvent>&) { callback(); });
    }

    // Not from a destructor: on Windows statics are destroyed under the loader lock, where joining
    // the SDK's threads would hang the exit.
    void shutdown() override
    {
        if (m_ok)
            link().cleanup();
        m_ok = false;
    }

    void sign_in(const Credential& c) override
    {
        ready();
        check(link().setHttpCredential(to_sdk(c)));
    }

    Credential refresh(const Credential& c) override
    {
        ready();
        const auto r = link().refreshHttpCredential(to_sdk(c));
        check(r);
        if (!r.data)
            throw CloudError(2001, "The token refresh returned nothing");
        return {r.data->userId, r.data->accessToken, r.data->refreshToken, r.data->accessTokenExpireTime, r.data->refreshTokenExpireTime};
    }

    void sign_out() override
    {
        ready();
        check(link().logout());
    }

    std::vector<CloudPrinter> printers() override
    {
        ready();
        const auto r = link().getPrinters();
        check(r);
        std::vector<CloudPrinter> out;
        if (!r.data)
            return out;
        for (const elink::PrinterInfo& p : r.data->printers) {
            if (p.networkMode != elink::NetworkMode::CLOUD)
                continue;
            add_secret(p.serialNumber);
            add_secret(p.printerId);
            CloudPrinter c{p.printerId, p.serialNumber, p.name, p.model, true};
            // An unknown state does not block an upload: the upload reports offline itself.
            if (const auto s = link().getPrinterStatus(elink::PrinterStatusParams(p.printerId)); s.isSuccess() && s.data)
                c.online = s.data->printerStatus.state != elink::PrinterState::OFFLINE;
            out.push_back(std::move(c));
        }
        return out;
    }

    std::vector<cc2::Tray> trays(const std::string& printer_id) override
    {
        ready();
        const auto r = link().getCanvasStatus(elink::GetCanvasStatusParams(printer_id));
        check(r);
        std::vector<cc2::Tray> out;
        if (!r.data)
            return out;
        for (const elink::CanvasInfo& canvas : r.data->canvases) {
            if (!canvas.connected)
                continue;
            for (const elink::TrayInfo& t : canvas.trays) {
                cc2::Tray tray;
                tray.canvas_id = canvas.canvasId;
                tray.tray_id   = t.trayId;
                tray.status    = t.status;
                tray.type      = cc2::printer_text(t.filamentType);
                tray.name      = cc2::printer_text(t.filamentName);
                tray.color     = cc2::normalize_color(t.filamentColor);
                tray.usable    = tray.status >= 1 && !tray.type.empty() && !tray.name.empty() && !tray.color.empty();
                out.push_back(std::move(tray));
            }
        }
        return out;
    }

    std::vector<cc2::FilamentUse> file_uses(const std::string& printer_id, const std::string& file) override
    {
        ready();
        elink::GetFileDetailParams params;
        params.printerId = printer_id;
        params.fileName  = file;
        const auto r     = link().getFileDetail(params);
        check(r);
        std::vector<cc2::FilamentUse> out;
        if (r.data)
            for (const elink::FilamentColorMapping& m : r.data->colorMapping)
                out.push_back({m.t, cc2::normalize_color(m.color), cc2::printer_text(m.type)});
        return out;
    }

    json status(const std::string& printer_id) override
    {
        ready();
        const auto r = link().getPrinterStatus(elink::PrinterStatusParams(printer_id));
        check(r);
        if (!r.data)
            return {{"state", "unknown"}};
        const elink::PrinterStatusData& s = *r.data;
        return {{"state", state_name(s.printerStatus.state)},
                {"progress_pct", s.printStatus.progress},
                {"file", cc2::printer_text(s.printStatus.fileName)},
                {"layer", s.printStatus.currentLayer},
                {"total_layers", s.printStatus.totalLayer},
                {"remaining_s", s.printStatus.estimatedTime}};
    }

    void upload(const std::string& printer_id, const std::string& local_path, const std::string& name,
                const std::function<bool(int)>& progress) override
    {
        ready();
        elink::FileUploadParams params;
        params.printerId         = printer_id;
        params.storageLocation   = "local";
        params.localFilePath     = local_path;
        params.fileName          = name;
        params.overwriteExisting = true;
        check(link().uploadFile(params, [&progress](const elink::FileUploadProgressData& p) { return progress(p.percentage); }));
    }

    void start(const std::string& printer_id, const StartOptions& o) override
    {
        ready();
        elink::StartPrintParams params;
        params.printerId       = printer_id;
        params.storageLocation = "local";
        params.fileName        = o.file;
        params.autoBedLeveling = o.bed_leveling;
        params.heatedBedType   = o.smooth_plate ? 1 : 0;
        params.enableTimeLapse = o.timelapse;
        if (o.slot_map.is_array())
            for (const json& e : o.slot_map)
                params.slotMap.push_back({e.at("t").get<int>(), e.at("canvas_id").get<int>(), e.at("tray_id").get<int>()});
        auto r = link().startPrint(params);
        // As ElegooSlicer: a printer without bed mesh data starts with leveling forced.
        if (static_cast<int>(r.code) == CloudError::missing_bed_leveling) {
            params.bedLevelForce = true;
            r                    = link().startPrint(params);
        }
        check(r);
    }

private:
    void ready() const
    {
        if (!m_ok)
            throw CloudError(2, "The Elegoo SDK did not initialize; see the log");
    }

    bool m_ok = false;
};

} // namespace

bool built_with_sdk() { return true; }

std::shared_ptr<CloudService> make_sdk_service(const SdkConfig& config)
{
    static std::once_flag once; // the SDK is a process singleton: one service only
    std::shared_ptr<CloudService> service;
    std::call_once(once, [&] { service = std::make_shared<SdkCloudService>(config); });
    if (!service)
        throw CloudError(2, "The Elegoo SDK service exists already");
    return service;
}

#else

namespace {

class MissingSdk : public CloudService
{
    [[noreturn]] static void fail() { throw CloudError(CloudError::not_built, "This AISlicer was built without Elegoo cloud support"); }

public:
    void                          sign_in(const Credential&) override { fail(); }
    Credential                    refresh(const Credential&) override { fail(); }
    void                          sign_out() override { fail(); }
    std::vector<CloudPrinter>     printers() override { fail(); }
    std::vector<cc2::Tray>        trays(const std::string&) override { fail(); }
    std::vector<cc2::FilamentUse> file_uses(const std::string&, const std::string&) override { fail(); }
    json                          status(const std::string&) override { fail(); }
    void upload(const std::string&, const std::string&, const std::string&, const std::function<bool(int)>&) override { fail(); }
    void start(const std::string&, const StartOptions&) override { fail(); }
};

} // namespace

bool built_with_sdk() { return false; }

std::shared_ptr<CloudService> make_sdk_service(const SdkConfig&) { return std::make_shared<MissingSdk>(); }

#endif

} // namespace Slic3r::AISlicer::elegoo
