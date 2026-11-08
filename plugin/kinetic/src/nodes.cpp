#include "nodes.hpp"

#include <algorithm>

#include <wayfire/output.hpp>

namespace kinetic
{
namespace
{
wf::pointf_t center_of(const wf::geometry_t& g)
{
    return {g.x + g.width / 2.0, g.y + g.height / 2.0};
}

}

/* ---- snapshot ------------------------------------------------------------ */

class snapshot_node_t::render_instance_t :
    public wf::scene::simple_render_instance_t<snapshot_node_t>
{
  public:
    using simple_render_instance_t::simple_render_instance_t;

    void render(const wf::scene::render_instruction_t& data) override
    {
        auto tex = wf::texture_t::from_aux(self->buffer);
        data.pass->add_texture(tex, data.target, self->bbox, data.damage);
    }
};

snapshot_node_t::snapshot_node_t(wayfire_view view) : node_t(false)
{
    bbox = view->get_surface_root_node()->get_bounding_box();
    view->take_snapshot(buffer);
}

void snapshot_node_t::gen_render_instances(std::vector<wf::scene::render_instance_uptr>& instances,
    wf::scene::damage_callback push_damage, wf::output_t *shown_on)
{
    instances.push_back(std::make_unique<render_instance_t>(this, push_damage, shown_on));
}

/* ---- crossfade ----------------------------------------------------------- */

class crossfade_node_t::overlay_instance_t : public wf::scene::render_instance_t
{
    std::shared_ptr<crossfade_node_t> self;

  public:
    explicit overlay_instance_t(crossfade_node_t *self)
    {
        this->self = std::dynamic_pointer_cast<crossfade_node_t>(self->shared_from_this());
    }

    void schedule_instructions(std::vector<wf::scene::render_instruction_t>& instructions,
        const wf::render_target_t& target, wf::regionf_t& damage) override
    {
        if (self->overlay_alpha <= 0.0)
        {
            return;
        }

        instructions.push_back(wf::scene::render_instruction_t{
            .instance = this,
            .target   = target,
            .damage   = damage & self->displayed,
        });
    }

    void render(const wf::scene::render_instruction_t& data) override
    {
        auto tex = wf::texture_t::from_aux(self->buffer);
        data.pass->add_texture(tex, data.target, self->displayed, data.damage,
            std::clamp(self->overlay_alpha, 0.0, 1.0));
    }
};

crossfade_node_t::crossfade_node_t(wayfire_toplevel_view view) :
    view_2d_transformer_t(view), tview(view)
{
    capture();
}

void crossfade_node_t::capture()
{
    /* Only the window geometry, without shadows: the snapshot is stretched
     * onto the displayed geometry, which always lies within the transformed
     * live view, so it never draws outside this node's bounding box. */
    auto root   = tview->get_surface_root_node();
    auto output = tview->get_output();
    displayed   = tview->get_geometry();
    const float scale = output ? output->handle->scale : 1.0f;
    buffer.allocate(wf::dimensions(displayed), scale,
        wf::buffer_allocation_hints_t{.hdr_linear = output && output->is_hdr()});

    wf::render_target_t target{buffer};
    target.geometry = displayed;
    target.scale    = scale;

    std::vector<wf::scene::render_instance_uptr> instances;
    root->gen_render_instances(instances, [] (auto) {}, output);

    wf::render_pass_params_t params;
    params.background_color = {0, 0, 0, 0};
    params.damage    = displayed;
    params.target    = target;
    params.instances = &instances;
    params.flags     = wf::RPASS_CLEAR_BACKGROUND;
    wf::render_pass_t::run(params);
}

float crossfade_node_t::get_scale_x() const
{
    auto g = tview->get_geometry();
    return g.width > 0 ? displayed.width / g.width : 1.0;
}

float crossfade_node_t::get_scale_y() const
{
    auto g = tview->get_geometry();
    return g.height > 0 ? displayed.height / g.height : 1.0;
}

float crossfade_node_t::get_translation_x() const
{
    return center_of(displayed).x - center_of(tview->get_geometry()).x;
}

float crossfade_node_t::get_translation_y() const
{
    return center_of(displayed).y - center_of(tview->get_geometry()).y;
}


void crossfade_node_t::gen_render_instances(std::vector<wf::scene::render_instance_uptr>& instances,
    wf::scene::damage_callback push_damage, wf::output_t *shown_on)
{
    /* Instances are sorted front to back: the old snapshot goes on top. */
    instances.push_back(std::make_unique<overlay_instance_t>(this));
    view_2d_transformer_t::gen_render_instances(instances, push_damage, shown_on);
}
}
