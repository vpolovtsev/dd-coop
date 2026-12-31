#include "dd2_adapter.hpp"
#include "dd2_runtime.hpp"

#include <reframework/API.hpp>
#include <windows.h>

#include <atomic>
#include <optional>
#include <type_traits>

namespace ddcoop::dd2 {
namespace {

std::mutex lifecycleMutex;
Dd2SaveGate saveGate;
std::optional<Dd2CoopAdapter> adapter;
std::optional<Dd2CoopRuntime> runtime;
std::atomic_bool refreshRequested{};

void onDrawUi(REFImGuiFrameCbData*) noexcept {
    // Lua owns the panel. Request a fresh sample once at first UI draw.
    static std::atomic_flag seen;
    if (!seen.test_and_set()) refreshRequested = true;
}

void shutdown() noexcept {
    try {
        if (runtime) runtime->stop(true);
    } catch (...) {
        logLine("error=dd2_runtime_stop");
    }
    saveGate.uninstall();
    sdk::shutdownTitleHook();
    runtime.reset();
    adapter.reset();
}

void onTerminate() noexcept {
    try {
        std::lock_guard lock(lifecycleMutex);
        logLine("event=terminate_entry_fired");
        // The pre-Terminate entry still has live managers for final restoration.
        sdk::UpdateScope cleanup;
        shutdown();
    } catch (...) {
        logLine("error=dd2_terminate");
    }
}

void onFrame() noexcept {
    try {
        std::lock_guard lock(lifecycleMutex);
        if (!runtime) return;
        sdk::UpdateScope update;
        try {
            runtime->onFrame(refreshRequested.exchange(false));
        } catch (...) {
            logLine("error=simulation_disabled");
            shutdown();
        }
    } catch (...) {
        logLine("error=dd2_frame");
    }
}

bool initializePlugin(const REFrameworkPluginInitializeParam* param) {
    reframework::API::initialize(param);
    std::wstring path(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) return false;
    path.resize(length);
    const std::filesystem::path executable(path);
    if (!openLog(executable.parent_path() / "dd2_coop.log")) return false;
    if (!adapter.emplace(executable, saveGate).isBuildVerified()) return false;

    const auto* f = param->functions;
    const auto* sdk = param->sdk;
    if (!f || !f->on_post_application_entry || !f->on_pre_application_entry ||
        !sdk || !sdk->functions || !sdk->functions->get_tdb || !sdk->functions->get_managed_singleton ||
        !sdk->functions->get_vm_context || !sdk->vm_context || !sdk->vm_context->has_exception ||
        !sdk->functions->add_hook || !sdk->functions->remove_hook ||
        !sdk->managed_object || !sdk->managed_object->get_type_definition ||
        !sdk->managed_object->is_managed_object ||
        !sdk->managed_object->add_ref || !sdk->managed_object->release ||
        !sdk->tdb || !sdk->tdb->find_type || !sdk->tdb->get_num_types || !sdk->tdb->get_type ||
        !sdk->type_definition || !sdk->type_definition->get_valuetype_size ||
        !sdk->type_definition->is_enum || !sdk->type_definition->get_underlying_type ||
        !sdk->type_definition->is_derived_from || !sdk->type_definition->find_method ||
        !sdk->type_definition->get_namespace || !sdk->type_definition->find_field ||
        !sdk->type_definition->get_full_name || !sdk->type_definition->get_num_methods ||
        !sdk->type_definition->get_num_fields || !sdk->type_definition->get_methods ||
        !sdk->type_definition->get_fields || !sdk->type_definition->get_parent_type ||
        !sdk->type_definition->get_size || !sdk->method || !sdk->method->invoke ||
        !sdk->method->get_function ||
        !sdk->method->get_declaring_type || !sdk->method->get_name ||
        !sdk->method->get_return_type || !sdk->method->get_params ||
        !sdk->method->get_num_params || !sdk->method->is_static ||
        !sdk->method->get_virtual_index || !sdk->field || !sdk->field->get_name ||
        !sdk->field->get_type || !sdk->field->get_offset_from_base ||
        !sdk->field->get_offset_from_fieldptr || !sdk->field->is_static ||
        !sdk->field->get_data_raw || !sdk->field->is_literal || !sdk->field->get_init_data) {
        logLine("error=incomplete_sdk");
        return false;
    }
    runtime.emplace(*adapter, saveGate, executable.parent_path());
    if (!f->on_pre_application_entry("Terminate", onTerminate)) {
        logLine("error=terminate_entry_unavailable");
        runtime.reset();
        adapter.reset();
        return false;
    }
    // Application callbacks cannot be unregistered. Stay loaded on partial registration.
    try {
        if (!f->on_post_application_entry("UpdateBehavior", onFrame)) {
            logLine("error=update_registration disabled=true");
            onTerminate();
            return true;
        }
        if (!f->on_imgui_draw_ui || !f->on_imgui_draw_ui(onDrawUi)) {
            logLine("event=ui_callback_unavailable");
        }
        logLine("event=initialized phase=5");
    } catch (...) {
        onTerminate();
    }
    return true;
}

} // namespace
} // namespace ddcoop::dd2

extern "C" __declspec(dllexport) void reframework_plugin_required_version(
    REFrameworkPluginVersion* version) noexcept {
    if (version) {
        *version = {REFRAMEWORK_PLUGIN_VERSION_MAJOR, REFRAMEWORK_PLUGIN_VERSION_MINOR,
                    REFRAMEWORK_PLUGIN_VERSION_PATCH, "DD2"};
    }
}

extern "C" __declspec(dllexport) bool reframework_plugin_initialize(
    const REFrameworkPluginInitializeParam* param) noexcept {
    try {
        if (ddcoop::dd2::initializePlugin(param)) return true;
    } catch (...) {
        ddcoop::dd2::logLine("error=initialization_exception");
    }
    try {
        if (param && param->functions && param->functions->log_error) {
            param->functions->log_error("dd2_coop: initialization refused. Check host hash and dd2_coop.log");
        }
    } catch (...) {
        ddcoop::dd2::logLine("error=initialization_log_failed");
    }
    return false;
}

static_assert(std::is_convertible_v<decltype(&reframework_plugin_initialize), REFPluginInitializeFn>);
static_assert(std::is_convertible_v<decltype(&reframework_plugin_required_version), REFPluginRequiredVersionFn>);
