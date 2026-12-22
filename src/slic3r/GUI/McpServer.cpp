#include "McpServer.hpp"

#include "GUI_App.hpp"
#include "MainFrame.hpp"
#include "Plater.hpp"
#include "PartPlate.hpp"
#include "DeviceManager.hpp"
#include "DeviceCore/DevManager.h"
#include "DeviceCore/DevFilaSystem.h"
#include "DeviceCore/DevCamera.h"

#include "libslic3r/Model.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/Config.hpp"

#include <boost/asio.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <future>
#include <sstream>
#include <string>
#include <vector>

namespace Slic3r {
namespace GUI {

using json = nlohmann::json;
using tcp  = boost::asio::ip::tcp;

namespace {

json execute_on_main_thread(const std::string& method, const json& params)
{
    auto promise = std::make_shared<std::promise<json>>();
    std::future<json> fut = promise->get_future();

    wxGetApp().CallAfter([method, params, promise]() {
        try {
            GUI_App& app = wxGetApp();
            MainFrame* mf = app.mainframe;
            Plater* plater = app.plater();
            DeviceManager* dev_mgr = app.getDeviceManager();

            if (method == "ping" || method == "get_app_info") {
                json res;
                res["ok"] = true;
                res["app"] = "BambuStudio-MCP";
                res["has_mainframe"] = (mf != nullptr);
                res["window_shown"] = (mf != nullptr && mf->IsShown());
                res["has_plater"] = (plater != nullptr);
                if (plater) {
                    res["project_name"] = plater->get_project_name().ToUTF8().data();
                    res["is_empty"] = plater->is_empty_project();
                    res["is_slicing"] = plater->is_any_job_running();
                    res["curr_plate_index"] = plater->get_partplate_list().get_curr_plate_index();
                    res["plate_count"] = static_cast<int>(plater->get_partplate_list().get_plate_list().size());
                }
                if (app.preset_bundle) {
                    res["printer_preset"] = app.preset_bundle->printers.get_selected_preset_name();
                    res["print_preset"] = app.preset_bundle->prints.get_selected_preset_name();
                }
                promise->set_value(res);
                return;
            }

            if (method == "window_control") {
                if (!mf) {
                    promise->set_value({{"ok", false}, {"error", "MainFrame not initialized"}});
                    return;
                }
                bool show = params.value("show", true);
                mf->Show(show);
                if (show) {
                    mf->Iconize(false);
                    mf->Raise();
                }
                promise->set_value({{"ok", true}, {"window_shown", mf->IsShown()}});
                return;
            }

            if (method == "select_tab") {
                if (!mf) {
                    promise->set_value({{"ok", false}, {"error", "MainFrame not initialized"}});
                    return;
                }
                int tab = params.value("tab", 0);
                mf->select_tab(static_cast<size_t>(tab));
                promise->set_value({{"ok", true}, {"tab", tab}});
                return;
            }

            if (method == "load_file") {
                if (!plater) {
                    promise->set_value({{"ok", false}, {"error", "Plater not initialized"}});
                    return;
                }
                std::string path = params.value("path", "");
                if (path.empty()) {
                    promise->set_value({{"ok", false}, {"error", "Missing 'path'"}});
                    return;
                }
                bool clear = params.value("clear", false);
                if (clear) {
                    plater->delete_all_objects_from_model();
                }
                auto loaded = plater->load_files(std::vector<std::string>{path});
                promise->set_value({{"ok", true}, {"loaded_count", loaded.size()}, {"path", path}});
                return;
            }

            if (method == "clear_plate") {
                if (!plater) {
                    promise->set_value({{"ok", false}, {"error", "Plater not initialized"}});
                    return;
                }
                plater->delete_all_objects_from_model();
                promise->set_value({{"ok", true}});
                return;
            }

            if (method == "arrange") {
                if (!plater) {
                    promise->set_value({{"ok", false}, {"error", "Plater not initialized"}});
                    return;
                }
                plater->arrange();
                promise->set_value({{"ok", true}});
                return;
            }

            if (method == "get_objects") {
                if (!plater) {
                    promise->set_value({{"ok", false}, {"error", "Plater not initialized"}});
                    return;
                }
                const Model& model = plater->model();
                json objs = json::array();
                for (size_t i = 0; i < model.objects.size(); ++i) {
                    const ModelObject* obj = model.objects[i];
                    json o;
                    o["index"] = i;
                    o["name"] = obj->name;
                    o["instances"] = obj->instances.size();
                    json vols = json::array();
                    for (size_t v = 0; v < obj->volumes.size(); ++v) {
                        const ModelVolume* vol = obj->volumes[v];
                        auto bb = vol->mesh().bounding_box();
                        vols.push_back({
                            {"index", v},
                            {"name", vol->name},
                            {"extruder_id", vol->extruder_id()},
                            {"facets", vol->mesh().facets_count()},
                            {"is_mm_painted", vol->is_mm_painted()},
                            {"is_fdm_support_painted", vol->is_fdm_support_painted()},
                            {"bbox_min", {bb.min.x(), bb.min.y(), bb.min.z()}},
                            {"bbox_max", {bb.max.x(), bb.max.y(), bb.max.z()}}
                        });
                    }
                    o["volumes"] = vols;
                    objs.push_back(o);
                }
                promise->set_value({{"ok", true}, {"objects", objs}});
                return;
            }

            if (method == "paint_object") {
                if (!plater) {
                    promise->set_value({{"ok", false}, {"error", "Plater not initialized"}});
                    return;
                }
                int obj_idx = params.value("object_idx", 0);
                int vol_idx = params.value("volume_idx", 0);
                int extruder_idx = params.value("extruder_idx", 0); // 0-based
                std::string mode = params.value("mode", "all");     // "all", "height_range", "clear", "volume_extruder"

                Model& model = plater->model();
                if (obj_idx < 0 || static_cast<size_t>(obj_idx) >= model.objects.size()) {
                    promise->set_value({{"ok", false}, {"error", "Invalid object_idx"}});
                    return;
                }
                ModelObject* obj = model.objects[obj_idx];
                if (vol_idx < 0 || static_cast<size_t>(vol_idx) >= obj->volumes.size()) {
                    promise->set_value({{"ok", false}, {"error", "Invalid volume_idx"}});
                    return;
                }
                ModelVolume* vol = obj->volumes[vol_idx];

                if (mode == "volume_extruder") {
                    vol->config.set_key_value("extruder", new ConfigOptionInt(extruder_idx + 1));
                    plater->update();
                    promise->set_value({{"ok", true}, {"mode", mode}, {"extruder_idx", extruder_idx}});
                    return;
                }

                if (mode == "clear") {
                    vol->mmu_segmentation_facets.reset();
                    plater->update();
                    promise->set_value({{"ok", true}, {"mode", "clear"}});
                    return;
                }

                const TriangleMesh& mesh = vol->mesh();
                TriangleSelector selector(mesh);
                if (!vol->mmu_segmentation_facets.empty()) {
                    selector.deserialize(vol->mmu_segmentation_facets.get_data());
                }

                EnforcerBlockerType target_state = static_cast<EnforcerBlockerType>(extruder_idx + 1);
                int painted_count = 0;

                if (mode == "all") {
                    for (int f = 0; f < static_cast<int>(mesh.facets_count()); ++f) {
                        selector.set_facet(f, target_state);
                        ++painted_count;
                    }
                } else if (mode == "height_range") {
                    double z_min = params.value("z_min", -1e9);
                    double z_max = params.value("z_max", 1e9);
                    const auto& its = mesh.its;
                    for (int f = 0; f < static_cast<int>(its.indices.size()); ++f) {
                        const Vec3i& tri = its.indices[f];
                        double cz = (its.vertices[tri[0]].z() + its.vertices[tri[1]].z() + its.vertices[tri[2]].z()) / 3.0;
                        if (cz >= z_min && cz <= z_max) {
                            selector.set_facet(f, target_state);
                            ++painted_count;
                        }
                    }
                } else {
                    promise->set_value({{"ok", false}, {"error", "Unknown paint mode: " + mode}});
                    return;
                }

                vol->mmu_segmentation_facets.set(selector);
                plater->update();
                promise->set_value({{"ok", true}, {"mode", mode}, {"painted_facets", painted_count}, {"extruder_idx", extruder_idx}});
                return;
            }

            if (method == "get_presets") {
                if (!app.preset_bundle) {
                    promise->set_value({{"ok", false}, {"error", "PresetBundle not initialized"}});
                    return;
                }
                json res;
                res["ok"] = true;
                res["printer"] = app.preset_bundle->printers.get_selected_preset_name();
                res["print"] = app.preset_bundle->prints.get_selected_preset_name();
                json fils = json::array();
                if (plater) {
                    for (const auto& name : plater->get_current_filaments_preset_names()) {
                        fils.push_back(name);
                    }
                }
                res["filaments"] = fils;
                promise->set_value(res);
                return;
            }

            if (method == "set_config_option") {
                if (!app.preset_bundle || !plater) {
                    promise->set_value({{"ok", false}, {"error", "PresetBundle or Plater not initialized"}});
                    return;
                }
                std::string target = params.value("target", "print"); // "print", "filament", "printer"
                std::string key = params.value("key", "");
                if (key.empty() || !params.contains("value")) {
                    promise->set_value({{"ok", false}, {"error", "Missing 'key' or 'value'"}});
                    return;
                }
                std::string val_str;
                if (params["value"].is_string()) {
                    val_str = params["value"].get<std::string>();
                } else {
                    val_str = params["value"].dump();
                }

                PresetCollection* coll = &app.preset_bundle->prints;
                if (target == "filament") {
                    coll = &app.preset_bundle->filaments;
                } else if (target == "printer") {
                    coll = &app.preset_bundle->printers;
                }

                DynamicPrintConfig& cfg = coll->get_edited_preset().config;
                if (!cfg.set_deserialize(key, val_str, ConfigSubstitutionContext(ForwardCompatibilitySubstitutionRule::Enable))) {
                    promise->set_value({{"ok", false}, {"error", "Failed to set key '" + key + "' to '" + val_str + "'"}});
                    return;
                }
                app.update_ui_from_settings();
                promise->set_value({{"ok", true}, {"target", target}, {"key", key}, {"value", val_str}});
                return;
            }

            if (method == "slice") {
                if (!plater) {
                    promise->set_value({{"ok", false}, {"error", "Plater not initialized"}});
                    return;
                }
                plater->reslice();
                promise->set_value({{"ok", true}, {"status", "slicing_started"}});
                return;
            }

            if (method == "get_slice_result") {
                if (!plater) {
                    promise->set_value({{"ok", false}, {"error", "Plater not initialized"}});
                    return;
                }
                PartPlate* plate = plater->get_partplate_list().get_curr_plate();
                if (!plate) {
                    promise->set_value({{"ok", false}, {"error", "No current plate"}});
                    return;
                }
                GCodeProcessorResult* result = plate->get_slice_result();
                bool is_slicing = plater->is_any_job_running();
                if (!result || is_slicing) {
                    promise->set_value({
                        {"ok", true},
                        {"is_sliced", false},
                        {"is_slicing", is_slicing}
                    });
                    return;
                }

                const auto& stats = result->print_statistics;
                const auto& mode_normal = stats.modes[static_cast<size_t>(GCodeProcessorResult::PrintEstimatedStatistics::ETimeMode::Normal)];

                json fils = json::array();
                double total_g = 0.0;
                double total_m = 0.0;
                for (const auto& fi : plate->slice_filaments_info) {
                    total_g += fi.used_g;
                    total_m += fi.used_m;
                    fils.push_back({
                        {"id", fi.id},
                        {"type", fi.type},
                        {"color", fi.color},
                        {"used_g", fi.used_g},
                        {"used_m", fi.used_m},
                        {"tray_id", fi.tray_id},
                        {"remain", fi.remain}
                    });
                }

                promise->set_value({
                    {"ok", true},
                    {"is_sliced", true},
                    {"is_slicing", false},
                    {"estimated_time_sec", mode_normal.time},
                    {"prepare_time_sec", mode_normal.prepare_time},
                    {"total_filament_changes", stats.total_filament_changes},
                    {"total_used_g", total_g},
                    {"total_used_m", total_m},
                    {"filaments", fils}
                });
                return;
            }

            if (method == "export_3mf") {
                if (!plater) {
                    promise->set_value({{"ok", false}, {"error", "Plater not initialized"}});
                    return;
                }
                std::string path = params.value("path", "");
                if (path.empty()) {
                    promise->set_value({{"ok", false}, {"error", "Missing 'path'"}});
                    return;
                }
                int rc = plater->export_3mf(boost::filesystem::path(path));
                promise->set_value({{"ok", rc == 0}, {"return_code", rc}, {"path", path}});
                return;
            }

            if (method == "print_plate") {
                if (!plater) {
                    promise->set_value({{"ok", false}, {"error", "Plater not initialized"}});
                    return;
                }
                int plate_idx = params.value("plate_idx", -1);
                int rc = plater->send_gcode(plate_idx);
                promise->set_value({{"ok", rc == 0}, {"return_code", rc}, {"plate_idx", plate_idx}});
                return;
            }

            if (method == "get_printer_status") {
                if (!dev_mgr) {
                    promise->set_value({{"ok", false}, {"error", "DeviceManager not initialized"}});
                    return;
                }
                MachineObject* m = dev_mgr->get_selected_machine();
                if (!m) {
                    promise->set_value({{"ok", false}, {"error", "No printer selected"}});
                    return;
                }

                json ams_list = json::array();
                if (m->GetFilaSystem()) {
                    for (const auto& kv : m->GetFilaSystem()->GetAmsList()) {
                        const DevAms* ams = kv.second;
                        if (!ams) continue;
                        json trays = json::array();
                        for (const auto& tkv : ams->GetTrays()) {
                            const DevAmsTray* t = tkv.second;
                            if (!t) continue;
                            trays.push_back({
                                {"id", t->id},
                                {"type", t->m_fila_type},
                                {"color", t->color},
                                {"remain", t->remain},
                                {"setting_id", t->setting_id},
                                {"is_bbl", t->is_bbl}
                            });
                        }
                        ams_list.push_back({
                            {"ams_id", ams->GetAmsId()},
                            {"humidity_level", ams->GetHumidityLevel()},
                            {"trays", trays}
                        });
                    }
                }

                bool cam_ready = (m->GetCamera() && m->GetCamera()->IsIpcamReady());
                promise->set_value({
                    {"ok", true},
                    {"dev_id", m->dev_id},
                    {"dev_name", m->dev_name},
                    {"printer_type", m->printer_type},
                    {"is_online", m->is_online()},
                    {"is_lan_mode", m->is_lan_mode_printer()},
                    {"is_cloud_mode", m->is_cloud_mode_printer()},
                    {"print_status", m->print_status},
                    {"mc_print_percent", m->mc_print_percent},
                    {"mc_left_time_sec", m->mc_left_time},
                    {"curr_layer", m->curr_layer},
                    {"total_layers", m->total_layers},
                    {"print_error", m->print_error},
                    {"print_error_str", m->get_print_error_str()},
                    {"printing_speed_mag", m->printing_speed_mag},
                    {"camera_ready", cam_ready},
                    {"camera_recording", m->camera_recording},
                    {"camera_timelapse", m->camera_timelapse},
                    {"ams", ams_list}
                });
                return;
            }

            if (method == "printer_control") {
                if (!dev_mgr) {
                    promise->set_value({{"ok", false}, {"error", "DeviceManager not initialized"}});
                    return;
                }
                MachineObject* m = dev_mgr->get_selected_machine();
                if (!m) {
                    promise->set_value({{"ok", false}, {"error", "No printer selected"}});
                    return;
                }
                std::string action = params.value("action", "");
                int rc = -1;
                if (action == "pause") {
                    rc = m->command_task_pause();
                } else if (action == "resume") {
                    rc = m->command_task_resume();
                } else if (action == "abort" || action == "stop") {
                    rc = m->command_task_abort();
                } else if (action == "set_bed_temp") {
                    rc = m->command_set_bed(params.value("value", 0));
                } else if (action == "set_nozzle_temp") {
                    rc = m->command_set_nozzle(params.value("value", 0));
                } else if (action == "ams_select_tray") {
                    rc = m->command_ams_select_tray(params.value("tray_id", "0"));
                } else if (action == "ams_refresh_rfid") {
                    rc = m->command_ams_refresh_rfid(params.value("tray_id", "0"));
                } else if (action == "camera_record") {
                    rc = m->command_ipcam_record(params.value("on", false));
                } else if (action == "camera_timelapse") {
                    rc = m->command_ipcam_timelapse(params.value("on", false));
                } else {
                    promise->set_value({{"ok", false}, {"error", "Unknown action: " + action}});
                    return;
                }
                promise->set_value({{"ok", rc == 0}, {"action", action}, {"return_code", rc}});
                return;
            }

            promise->set_value({{"ok", false}, {"error", "Unknown method: " + method}});
        } catch (const std::exception& e) {
            promise->set_value({{"ok", false}, {"error", std::string(e.what())}});
        } catch (...) {
            promise->set_value({{"ok", false}, {"error", "Unknown exception"}});
        }
    });

    return fut.get();
}

std::string build_http_response(int status_code, const std::string& status_text, const std::string& body)
{
    std::ostringstream oss;
    oss << "HTTP/1.1 " << status_code << " " << status_text << "\r\n"
        << "Content-Type: application/json; charset=utf-8\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Access-Control-Allow-Origin: *\r\n"
        << "Connection: close\r\n\r\n"
        << body;
    return oss.str();
}

void handle_client(tcp::socket sock)
{
    try {
        boost::asio::streambuf buf;
        boost::system::error_code ec;
        boost::asio::read_until(sock, buf, "\r\n\r\n", ec);
        if (ec) return;

        std::istream req_stream(&buf);
        std::string request_line;
        std::getline(req_stream, request_line);
        if (!request_line.empty() && request_line.back() == '\r')
            request_line.pop_back();

        size_t content_length = 0;
        std::string header_line;
        while (std::getline(req_stream, header_line)) {
            if (!header_line.empty() && header_line.back() == '\r')
                header_line.pop_back();
            if (header_line.empty()) break;

            std::string lower = header_line;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
            if (lower.rfind("content-length:", 0) == 0) {
                content_length = std::stoul(header_line.substr(15));
            }
        }

        std::string body;
        if (content_length > 0) {
            body.resize(content_length);
            size_t already_in_buf = buf.size();
            size_t to_copy = std::min(already_in_buf, content_length);
            if (to_copy > 0) {
                req_stream.read(&body[0], to_copy);
            }
            if (to_copy < content_length) {
                boost::asio::read(sock, boost::asio::buffer(&body[to_copy], content_length - to_copy), ec);
                if (ec) return;
            }
        }

        if (request_line.rfind("GET /health", 0) == 0) {
            std::string resp = build_http_response(200, "OK", R"({"ok":true,"service":"BambuStudio-MCP"})");
            boost::asio::write(sock, boost::asio::buffer(resp), ec);
            return;
        }

        json req_json = json::parse(body.empty() ? "{}" : body);
        std::string method = req_json.value("method", "");
        json params = req_json.contains("params") ? req_json["params"] : json::object();

        if (method.empty()) {
            std::string resp = build_http_response(400, "Bad Request", R"({"ok":false,"error":"Missing 'method'"})");
            boost::asio::write(sock, boost::asio::buffer(resp), ec);
            return;
        }

        json res = execute_on_main_thread(method, params);
        std::string resp = build_http_response(200, "OK", res.dump());
        boost::asio::write(sock, boost::asio::buffer(resp), ec);
    } catch (const std::exception& e) {
        boost::system::error_code ec;
        json err = {{"ok", false}, {"error", e.what()}};
        std::string resp = build_http_response(500, "Internal Server Error", err.dump());
        boost::asio::write(sock, boost::asio::buffer(resp), ec);
    }
}

} // namespace

McpServer& McpServer::instance()
{
    static McpServer inst;
    return inst;
}

McpServer::~McpServer()
{
    stop();
}

void McpServer::start(int port)
{
    if (m_running.exchange(true)) return;

    if (const char* env_port = std::getenv("BAMBU_MCP_PORT")) {
        try {
            int parsed = std::stoi(env_port);
            if (parsed > 0 && parsed < 65536) port = parsed;
        } catch (...) {}
    }
    m_port = port;

    m_thread = std::make_unique<std::thread>(&McpServer::run_loop, this);
}

void McpServer::stop()
{
    if (!m_running.exchange(false)) return;
    try {
        boost::asio::io_context ioc;
        tcp::socket wake(ioc);
        boost::system::error_code ec;
        wake.connect(tcp::endpoint(boost::asio::ip::make_address("127.0.0.1"), static_cast<unsigned short>(m_port)), ec);
    } catch (...) {}

    if (m_thread && m_thread->joinable()) {
        m_thread->join();
    }
    m_thread.reset();
}

void McpServer::run_loop()
{
    try {
        boost::asio::io_context ioc;
        tcp::acceptor acceptor(ioc, tcp::endpoint(boost::asio::ip::make_address("127.0.0.1"), static_cast<unsigned short>(m_port)));
        BOOST_LOG_TRIVIAL(info) << "BambuStudio McpServer listening on 127.0.0.1:" << m_port;

        while (m_running.load()) {
            tcp::socket sock(ioc);
            boost::system::error_code ec;
            acceptor.accept(sock, ec);
            if (ec || !m_running.load()) break;

            std::thread(handle_client, std::move(sock)).detach();
        }
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "BambuStudio McpServer failed: " << e.what();
        m_running.store(false);
    }
}

} // namespace GUI
} // namespace Slic3r
