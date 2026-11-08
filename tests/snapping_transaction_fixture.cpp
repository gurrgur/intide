// Test-only compositor plugin: reproduce indirect pending-transaction replacement.
#include <wayfire/core.hpp>
#include <wayfire/plugin.hpp>
#include <wayfire/toplevel-view.hpp>
#include <wayfire/plugins/common/shared-core-data.hpp>
#include <wayfire/plugins/ipc/ipc-helpers.hpp>
#include <wayfire/plugins/ipc/ipc-method-repository.hpp>
#include <wayfire/txn/transaction-manager.hpp>
#include <wayfire/txn/transaction.hpp>
#include <algorithm>

class snapping_transaction_fixture : public wf::plugin_interface_t
{
    class object : public wf::txn::transaction_object_t
    {
        bool ready;
      public:
        explicit object(bool ready) : ready(ready) {}
        void commit() override { if (ready) wf::txn::emit_object_ready(this); }
        void apply() override {}
    };

    wf::shared_data::ref_ptr_t<wf::ipc::method_repository_t> methods;
    wayfire_toplevel_view view;
    std::shared_ptr<object> companion;
    wf::wl_timer<false> replace;
    bool blocker_applied = false, restore_seen = false, restore_applied = false;
    bool replacement_applied = false, replacement_has_view = false;
    wf::signal::connection_t<wf::txn::transaction_applied_signal> on_blocker = [=] (auto)
    {
        blocker_applied = true;
    };
    wf::signal::connection_t<wf::txn::transaction_applied_signal> on_restore = [=] (auto)
    {
        restore_applied = true;
    };
    wf::signal::connection_t<wf::txn::transaction_applied_signal> on_replacement = [=] (auto ev)
    {
        replacement_applied = true;
        auto& objects = ev->self->get_objects();
        replacement_has_view = std::find(objects.begin(), objects.end(), view->toplevel()) != objects.end();
    };
    wf::signal::connection_t<wf::txn::new_transaction_signal> on_new = [=] (auto ev)
    {
        if (!view || restore_seen || !view->has_property("wfde-snapping-restore")) return;
        auto& objects = ev->tx->get_objects();
        if (std::find(objects.begin(), objects.end(), view->toplevel()) == objects.end()) return;
        restore_seen = true;
        // A(V,U) stays pending behind committed C(V,H).
        ev->tx->add_object(companion);
        ev->tx->connect(&on_restore);
        replace.set_timeout(20, [=] ()
        {
            // B(U) is announced without V, then absorbs A(V,U), destroying A without apply.
            auto tx = wf::txn::transaction_t::create();
            tx->add_object(companion);
            tx->connect(&on_replacement);
            wf::get_core().tx_manager->schedule_transaction(std::move(tx));
        });
    };
    wf::ipc::method_callback arm = [=] (wf::json_t data)
    {
        view = wf::toplevel_cast(wf::ipc::json_find_view_or_throw(data));
        if (!view || !view->is_mapped()) return wf::ipc::json_error("Expected mapped toplevel");
        blocker_applied = restore_seen = restore_applied = false;
        replacement_applied = replacement_has_view = false;
        companion = std::make_shared<object>(true);
        auto tx = wf::txn::transaction_t::create(500);
        tx->add_object(view->toplevel());
        tx->add_object(std::make_shared<object>(false));
        tx->connect(&on_blocker);
        wf::get_core().tx_manager->schedule_transaction(std::move(tx));
        return wf::ipc::json_ok();
    };
    wf::ipc::method_callback status = [=] (wf::json_t)
    {
        auto reply = wf::ipc::json_ok();
        reply["blocker_applied"] = blocker_applied;
        reply["restore_seen"] = restore_seen;
        reply["restore_applied"] = restore_applied;
        reply["replacement_applied"] = replacement_applied;
        reply["replacement_has_view"] = replacement_has_view;
        return reply;
    };

  public:
    void init() override
    {
        wf::get_core().tx_manager->connect(&on_new);
        methods->register_method("snapping-test/arm", arm);
        methods->register_method("snapping-test/status", status);
    }
    void fini() override
    {
        replace.disconnect();
        methods->unregister_method("snapping-test/arm");
        methods->unregister_method("snapping-test/status");
    }
};
DECLARE_WAYFIRE_PLUGIN(snapping_transaction_fixture);
