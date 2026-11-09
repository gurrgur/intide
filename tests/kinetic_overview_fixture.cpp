// Test-only IPC: inspect actual scene transforms and use core's state-change path.
#include <wayfire/core.hpp>
#include <wayfire/output.hpp>
#include <wayfire/plugin.hpp>
#include <wayfire/toplevel-view.hpp>
#include <wayfire/view-transform.hpp>
#include <wayfire/window-manager.hpp>
#include <wayfire/plugins/common/shared-core-data.hpp>
#include <wayfire/plugins/ipc/ipc-helpers.hpp>
#include <wayfire/plugins/ipc/ipc-method-repository.hpp>

class kinetic_overview_fixture : public wf::plugin_interface_t
{
    wf::shared_data::ref_ptr_t<wf::ipc::method_repository_t> methods;
    wf::ipc::method_callback inspect = [] (wf::json_t data)
    {
        auto view = wf::toplevel_cast(wf::ipc::json_find_view_or_throw(data));
        if (!view || !view->get_output()) return wf::ipc::json_error("Expected toplevel");
        if (data.has_member("minimized"))
            wf::get_core().default_wm->minimize_request(view, data["minimized"].as_bool());
        auto reply = wf::ipc::json_ok();
        reply["minimized"] = view->minimized;
        reply["enabled"] = view->get_root_node()->is_enabled();
        reply["overview"] = view->get_output()->is_plugin_active("overview");
        auto tr = view->get_transformed_node()->get_transformer<wf::scene::view_2d_transformer_t>(
            "kinetic-window");
        reply["transform"] = bool(tr);
        if (tr)
        {
            reply["alpha"] = double(tr->alpha);
            reply["scale"] = double(tr->scale_x);
            reply["dy"] = double(tr->translation_y);
        }
        return reply;
    };
  public:
    void init() override { methods->register_method("kinetic-test/inspect", inspect); }
    void fini() override { methods->unregister_method("kinetic-test/inspect"); }
};
DECLARE_WAYFIRE_PLUGIN(kinetic_overview_fixture);
