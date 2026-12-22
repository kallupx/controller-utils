#include "renderer.h"
#include "alignment.h"
#include "dashboard.h"
#include "model_renderer.h"
#include "pointer.h"
#include <chrono>
#include <fstream>

namespace ct::ui {
namespace {
template <class Difference> float squared_distance(Difference delta) {
    float squared = 0;
    for (int i = 0; i < 3; ++i) {
        const float gap = delta(i);
        squared += gap * gap;
    }
    return squared;
}

struct Overlays {
    Vr &vr;
    OverlayHandle handle;
    bool visible = false, geometry_checked = false;
    float height_ratio = 1;
    explicit Overlays(Vr &runtime) : vr(runtime), handle(vr.overlay) {}
    void initialize(const std::array<Matrix, 2> &head_from_eye) {
        check(
            vr.overlay->CreateOverlay("controllerutils.body.0", "Steam gamepad body", handle.out()),
            "create");
        check(vr.overlay->SetOverlayFlag(handle, vr::VROverlayFlags_VisibleInDashboard, true),
              "dashboard visibility");
        check(vr.overlay->SetOverlaySortOrder(handle, 100), "display order");
        check(vr.overlay->SetOverlayAlpha(handle, 1), "model opacity");
        check(vr.overlay->SetOverlayWidthInMeters(handle, 1.6f), "quad width");
        check(vr.overlay->SetOverlayFlag(handle, vr::VROverlayFlags_SideBySide_Parallel, true),
              "stereo");
        const auto parallel = identity();
        for (const auto &eye : head_from_eye)
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c)
                    if (std::abs(eye[c * 4 + r] - parallel[c * 4 + r]) > .001f)
                        throw std::runtime_error(
                            "this stereo quad requires parallel head-space eye axes");
    }
    void hide() {
        if (visible)
            check(vr.overlay->HideOverlay(handle), "hide");
        visible = false;
    }
    float quad_height() {
        vr::HmdMatrix34_t edges[2]{};
        for (int i = 0; i < 2; ++i)
            check(vr.overlay->GetTransformForOverlayCoordinates(
                      handle, vr::TrackingUniverseStanding, {.5f, float(i)}, &edges[i]),
                  i ? "quad top" : "quad bottom");
        const auto result =
            std::sqrt(squared_distance([&](int i) { return edges[1].m[i][3] - edges[0].m[i][3]; }));
        if (!std::isfinite(result) || result < .02f || result > 3.3f)
            throw std::runtime_error("unsupported stereo quad height");
        return result;
    }
    void render(ModelRenderer &gpu, const Matrix &head, const BodyPose &pose,
                const std::array<Matrix, 2> &head_from_eye) {
        auto quad = head;
        const auto center =
            ct::transform(ct::multiply(ct::inverse_rigid(head), pose.model), gpu.mesh_center);
        const std::array<ct::Point, 2> eyes{
            {{head_from_eye[0][12], head_from_eye[0][13], head_from_eye[0][14]},
             {head_from_eye[1][12], head_from_eye[1][13], head_from_eye[1][14]}}};
        const auto layout = ct::fit_model_quad(center, gpu.mesh_radius, eyes);
        if (!layout) {
            hide();
            return;
        }
        const float quad_width = layout->width;
        const auto position = ct::transform(head, layout->center);
        for (int i = 0; i < 3; ++i)
            quad[12 + i] = position[i];
        check(vr.overlay->SetOverlayWidthInMeters(handle, quad_width), "model crop width");
        gpu.begin_frame(pose.model);
        for (int index = 0; index < 2; ++index) {
            const auto &eye = head_from_eye[index];
            const auto projection = ct::quad_projection(
                quad_width, quad_width * height_ratio, .6f,
                {eye[12] - layout->center[0], eye[13] - layout->center[1], eye[14]});
            gpu.render_eye(projection, ct::inverse_rigid(ct::multiply(head, eye)), index);
        }
        gpu.end_frame();
        const auto transform = matrix34(quad);
        check(vr.overlay->SetOverlayTransformAbsolute(handle, vr::TrackingUniverseStanding,
                                                      &transform),
              "quad transform");
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        const vr::Texture_t texture = {
            reinterpret_cast<void *>(static_cast<uintptr_t>(gpu.texture)), vr::TextureType_OpenGL,
            vr::ColorSpace_Auto};
        check(vr.overlay->SetOverlayTexture(handle, &texture), "GPU texture");
        if (!geometry_checked) {
            const float initial = quad_height();
            check(vr.overlay->SetOverlayTexelAspect(handle, initial / quad_width),
                  "square stereo quad");
            const float height = quad_height();
            height_ratio = height / quad_width;
            if (std::abs(height_ratio - 1) > .01f)
                throw std::runtime_error("stereo quad dimensions did not match the render frustum");
            geometry_checked = true;
        }
        if (!visible)
            check(vr.overlay->ShowOverlay(handle), "show");
        visible = true;
    }
};

struct Scene {
    Vr &vr;
    Overlays overlays;
    Dashboard dashboard;
    ControllerPointer pointer;
    AlignmentOverlay alignment;
    std::optional<ct::Matrix> origin;
    ct::ui::BodyPose pose;
    bool active = false, running = true;
    double last_origin_attempt = 0;
    Scene(Vr &runtime, ct::ui::EventSink events, const std::filesystem::path &root)
        : vr(runtime), overlays(vr), dashboard(vr.overlay, std::move(events), root),
          pointer(vr,
                  [this](Event event) {
                      if (std::holds_alternative<PointerEnabled>(event) && dashboard.slider_drag)
                          dashboard.cancel_pointer();
                      dashboard.emit(std::move(event));
                  }),
          alignment(vr.overlay, dashboard.popup, dashboard.artwork.get(), vr.system) {
        overlays.initialize(pointer.head_from_eye);
        dashboard.initialize();
        origin = read_origin();
    }
    std::optional<Matrix> read_origin() {
        try {
            return matrix(vr.system->GetRawZeroPoseToStandingAbsoluteTrackingPose());
        } catch (const std::exception &) {
            return {};
        }
    }
    void accept(const ct::ui::Command &command) {
        if (dashboard.accept(command))
            return;
        if (pointer.accept(command)) {
            if (const auto op = std::get_if<Operation>(&command); op && *op == Operation::InputOff)
                dashboard.cancel_pointer();
            return;
        }
        if (const auto feedback = std::get_if<Feedback>(&command)) {
            alignment.accept(*feedback);
            if (feedback->active && (feedback->state == "connecting" || feedback->state == "palm"))
                active = false;
            return;
        }
        if (const auto next = std::get_if<ct::ui::BodyPose>(&command)) {
            if (next->optical_time < pose.optical_time ||
                next->position_time <= pose.position_time ||
                next->orientation_time <= pose.orientation_time)
                throw std::runtime_error("unordered renderer timestamps");
            pose = *next;
            active = true;
            return;
        }
        if (const auto op = std::get_if<ct::ui::Operation>(&command)) {
            if (*op == ct::ui::Operation::Hide) {
                alignment.hide();
                active = false;
                return;
            }
            if (*op == ct::ui::Operation::Quit) {
                running = active = false;
                return;
            }
        }
        throw std::runtime_error("unsupported renderer command");
    }
    bool frame(ModelRenderer &gpu, double now) {
        vr::VREvent_t event{};
        for (int count = 0; count < 64 && vr.system->PollNextEvent(&event, sizeof(event));
             ++count) {
            if (event.eventType == vr::VREvent_Quit) {
                running = false;
                dashboard.emit(ct::ui::Quit{});
            }
            if (event.eventType == vr::VREvent_IpdChanged)
                pointer.refresh_eyes();
            if (event.eventType == vr::VREvent_StandingZeroPoseReset ||
                event.eventType == vr::VREvent_SeatedZeroPoseReset ||
                event.eventType == vr::VREvent_ChaperoneUniverseHasChanged) {
                try {
                    const auto next =
                        matrix(vr.system->GetRawZeroPoseToStandingAbsoluteTrackingPose());
                    if (origin) {
                        const auto delta = ct::multiply(next, ct::inverse_rigid(*origin));
                        float difference = 0;
                        for (int i = 0; i < 16; ++i)
                            difference = std::max(difference, std::abs(next[i] - (*origin)[i]));
                        if (difference > 1e-5f) {
                            active = false;
                            pointer.set_enabled(false);
                            ct::ui::OriginChanged changed;
                            const auto transform = matrix34(delta);
                            for (int row = 0; row < 3; ++row)
                                std::copy_n(transform.m[row], 4,
                                            changed.transform.begin() + row * 4);
                            dashboard.emit(changed);
                        }
                    }
                    origin = next;
                } catch (const std::exception &) {
                    active = false;
                    origin.reset();
                }
            }
        }
        const auto head = vr.head();
        if (!origin && now - last_origin_attempt >= 1) {
            last_origin_attempt = now;
            origin = read_origin();
        }
        const bool dashboard_visible = vr.overlay->IsDashboardVisible();
        dashboard.events();
        pointer.update(head, now);
        dashboard.show_input_state(pointer.enabled, pointer.show_input_state());
        dashboard.set_instruction(alignment.instruction());
        dashboard.render(head.has_value(), dashboard_visible);
        const auto display_pose = pose.in_standing(origin.value_or(ct::identity()));
        bool valid = active && origin.has_value() && pose.fresh(now, 1.) && head.has_value();
        if (valid) {
            const auto distance = squared_distance(
                [&](int i) { return display_pose.model[12 + i] - (*head)[12 + i]; });
            valid = distance >= .05f * .05f && distance <= 1.5f * 1.5f;
        }
        const auto &input = pointer.controls;
        gpu.buttons.update(input.buttons, input.triggers, input.left_stick, input.right_stick,
                           input.time, now, running && valid);
        gpu.touchpads.update(input.buttons, input.left_pad, input.right_pad, input.time, now,
                             running && valid);
        if (running && valid)
            overlays.render(gpu, *head, display_pose, pointer.head_from_eye);
        else
            overlays.hide();
        alignment.render(head.has_value(), now);
        return head && (valid || dashboard_visible || alignment.presenting || pointer.enabled ||
                        pointer.keyboard_visible);
    }
};

void initialize_gpu(ModelRenderer &gpu, const std::filesystem::path &path, bool stereo) {
    std::ifstream source(path, std::ios::binary);
    if (!source)
        throw std::runtime_error("cannot open the controller mesh");
    auto vertices = read_mesh(source);
    const auto source_hash = mesh_hash(vertices);
    const auto with_asset = [&](const char *extension, const auto &read) {
        auto asset = path;
        asset.replace_extension(extension);
        if (std::filesystem::exists(asset)) {
            std::ifstream input(asset, std::ios::binary);
            read(input);
        }
    };
    with_asset(".buttons", [&](auto &input) { gpu.buttons.load(input, vertices, source_hash); });
    std::optional<Surface> appearance;
    with_asset(".surface",
               [&](auto &input) { appearance = read_surface(input, vertices, source_hash); });
    gpu.initialize(index_mesh(vertices), stereo, appearance ? &*appearance : nullptr);
}

} // namespace

class Renderer::Impl {
  public:
    ModelRenderer gpu;
    Vr vr;
    Presentation &presentation;
    std::unique_ptr<Scene> scene;
    Impl(Runtime &runtime, Presentation &channel, const std::filesystem::path &root)
        : vr(runtime), presentation(channel) {
        initialize_gpu(gpu, root / "assets/controller.stl", true);
        scene = std::make_unique<Scene>(
            vr, [&channel](Event event) { channel.emit(std::move(event)); }, root);
    }
    void run() {
        std::vector<Command> commands;
        while (presentation.running() && scene->running) {
            const auto start = std::chrono::steady_clock::now();
            presentation.commands(commands);
            for (const auto &command : commands) {
                scene->accept(command);
                if (!scene->running)
                    break;
            }
            if (!scene->running || !presentation.running())
                break;
            const bool active = scene->frame(gpu, native_time());
            const auto period = std::chrono::microseconds(active ? 11111 : 50000);
            presentation.wait_until(start + period, !active, !scene->active);
        }
        scene->overlays.hide();
    }
};
Renderer::Renderer(Runtime &runtime, Presentation &presentation, const std::filesystem::path &root)
    : implementation_(std::make_unique<Impl>(runtime, presentation, root)) {}
Renderer::~Renderer() = default;
void Renderer::run() {
    implementation_->run();
}
} // namespace ct::ui
