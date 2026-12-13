// Shows finished frames in a window through SDL's GPU API (Vulkan, Metal):
// each frame is uploaded as a texture and drawn letterboxed to the window,
// scaled without filtering.
#pragma once

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <span>
#include <string>

struct SDL_Window;
struct SDL_GPUDevice;
struct SDL_GPUGraphicsPipeline;
struct SDL_GPUSampler;
struct SDL_GPUTexture;
struct SDL_GPUTransferBuffer;
struct SDL_GPUCommandBuffer;
struct SDL_GPUShader;

namespace gpu {

struct ShaderCode;

// The device a window draws with, and loading the shaders for it.
class Device {
public:
    // false (and error() says why) when there is no GPU SDL can use with
    // shaders we have (Vulkan or Metal). Presents in mailbox mode when the
    // window can (fifo: always plain vsync).
    bool open(SDL_Window* window, bool fifo = false);
    // Without a window: drawing only off screen (gamerun).
    bool open_headless();
    ~Device();

    SDL_GPUDevice* get() const { return device_; }
    SDL_Window* window() const { return window_; }
    // The game shown on another window (an iPad's external monitor: tools/external_screen.hpp) from now on, window()
    // then drawn by Presenter::draw_own; null: on window() again (the other is then let go: before it's destroyed).
    // false: the other can't be drawn to (error() says why), nothing changed.
    bool show_on(SDL_Window* other);
    SDL_Window* output() const { return other_ ? other_ : window_; }
    const char* driver() const;
    // The graphics card and its driver, as the driver names them, for the log and reports (issue 35: a picture
    // fault seen on one player's PC only, and nothing saying which card): "NAME (API; driver NAME VERSION)".
    std::string description() const;
    bool mailbox() const { return mailbox_; } // else FIFO: presenting waits for the display
    const std::string& error() const { return error_; }

    enum class Stage { Vertex, Fragment };
    struct Resources {
        uint32_t samplers = 0, uniform_buffers = 0, storage_buffers = 0;
    };
    SDL_GPUShader* shader(const ShaderCode& code, Stage stage, const Resources& resources);

private:
    SDL_GPUDevice* device_ = nullptr;
    SDL_Window* window_ = nullptr;
    SDL_Window* other_ = nullptr; // (show_on)
    bool video_ = false; // open_headless started SDL's video
    bool mailbox_ = false;
    std::string error_;
};

class Presenter {
public:
    bool open(Device& device);
    ~Presenter();

    // Draws a frame of 0xAARRGGBB pixels (alpha ignored) to the window,
    // letterboxed to its aspect.
    void present(std::span<const uint32_t> pixels, int width, int height);
    // Draws the screen from the 2D layers below and above the 3D (width x
    // height, 0xAARRGGBB, 0 where nothing was drawn) and the 3D picture on
    // the GPU (any size; gpu::Real3dGpu::image), letterboxed. `extend`:
    // widescreen, the 3D that many screen pixels wider each side than the
    // 2D (gpu::Real3dGpu::open's), and the layers as wide (width + 2 *
    // extend, their sides filled in by m3::WideLayer; shaders/screen.frag).
    // `shift`: smooth motion, the layers below the 3D drawn that many of
    // their pixels on (the sky between two frames).
    void present_layers(std::span<const uint32_t> bottom, std::span<const uint32_t> top, SDL_GPUTexture* three_d,
                        int width, int height, int extend = 0, float shift_x = 0, float shift_y = 0);

    // The looks over the picture (shaders/look.glsl): CRT colours (0 off,
    // then kCrtColourNames' monitors, Supermodel's) and a screen filter
    // (0 off, 1 scanlines, 2 CRT).
    static constexpr const char* kCrtColourNames[] = {"Off", "Sega arcade (9300 K)", "Sony PVM (9300 K)",
                                                      "NTSC Japan (9300 K)", "NTSC US (6500 K)", "PAL (6500 K)"};
    static constexpr const char* kFilterNames[] = {"Off", "Scanlines", "CRT"};
    void set_look(int crt_colours, int filter);
    // How the 2D layers (the arcade's 496 x 384) are scaled to the window
    // (shaders/screen.frag): 0 sharp (each pixel the arcade pixel it falls in,
    // as before; the default here, so gamerun's picture hashes stay), 1
    // sharp-smooth (blocks of one size, their edges blended: the window's
    // default), 2 smooth (bilinear), 3 bicubic, 4 biquintic (Supermodel's 2D
    // upscaling filters).
    static constexpr const char* kLayerNames[] = {"Sharp", "Sharp-smooth", "Smooth", "Bicubic", "Biquintic"};
    // Softness, 0-100: sharp-smooth's blended edge (25: one window pixel), the
    // other filters' mix with the sharp picture (100: the filter's whole).
    static constexpr int kSoftnessDefault[] = {0, 25, 100, 100, 100};
    void set_layers(int scaling, int softness);

    // Draws into this texture (width x height, B8G8R8A8, a colour target)
    // instead of the window: gamerun, timing the screen's pass. Null: the
    // window.
    void set_target(SDL_GPUTexture* texture, uint32_t width, uint32_t height) {
        target_ = texture;
        target_width_ = width;
        target_height_ = height;
    }

    // Drawn over each picture, in its command buffer, onto the window's
    // texture (width x height pixels): the menu.
    std::function<void(SDL_GPUCommandBuffer*, SDL_GPUTexture*, uint32_t, uint32_t)> overlay;
    // Called after each picture, once it's on its way (the iPad's own screen is drawn then, the game on a monitor).
    std::function<void()> presented;
    // Draws the device's own window while the game is on another (Device::show_on): black, then `page` over it. Never
    // waits for the display: false if its pictures are all still on their way (nothing drawn: to be asked again).
    bool draw_own(const std::function<void(SDL_GPUCommandBuffer*, SDL_GPUTexture*, uint32_t, uint32_t)>& page);

    // A screenshot (F12): the next picture also drawn, as the window draws it (its looks, its shape) but without
    // the overlay, at width x height, and read back; take_capture gives it (0xAARRGGBB), once.
    void request_capture(int width, int height) { capture_width_ = width, capture_height_ = height; }
    bool take_capture(std::vector<uint32_t>& pixels, int& width, int& height);

private:
    void pass_into(SDL_GPUCommandBuffer* cmd, SDL_GPUGraphicsPipeline* pipeline, std::initializer_list<SDL_GPUTexture*> inputs,
                   int width, int height, uint32_t smooth_input, int extend, SDL_GPUTexture* target, uint32_t tw, uint32_t th);
    void capture(SDL_GPUCommandBuffer* cmd, SDL_GPUGraphicsPipeline* pipeline, std::initializer_list<SDL_GPUTexture*> inputs,
                 int width, int height, uint32_t smooth_input, int extend);
    int capture_width_ = 0, capture_height_ = 0, captured_width_ = 0, captured_height_ = 0;
    std::vector<uint32_t> captured_;
    void resize(int width, int height);
    bool upload(SDL_GPUCommandBuffer* cmd, std::initializer_list<std::span<const uint32_t>> frames, int width, int height);
    void draw(SDL_GPUCommandBuffer* cmd, SDL_GPUGraphicsPipeline* pipeline, std::initializer_list<SDL_GPUTexture*> inputs,
              int width, int height, uint32_t smooth_input = UINT32_MAX, // that input filtered
              int extend = 0);

    Device* device_ = nullptr;
    SDL_GPUGraphicsPipeline *pipeline_ = nullptr, *screen_pipeline_ = nullptr;
    SDL_GPUSampler *sampler_ = nullptr, *smooth_ = nullptr; // nearest; linear with mipmaps (the 3D)
    SDL_GPUTexture* textures_[2] = {}; // the frame, or the layers below and above the 3D
    SDL_GPUTransferBuffer* upload_ = nullptr;
    int width_ = 0, height_ = 0;
    SDL_GPUTexture* target_ = nullptr;
    float shift_[2] = {}; // present_layers' shift, for draw
    uint32_t target_width_ = 0, target_height_ = 0;
    int crt_colours_ = 0, filter_ = 0, layers_ = 0;
    float softness_ = 0.25f;
    // The filter's gain, for the picture's size and lines it was worked out for.
    float gain_ = 1;
    int gain_height_ = 0, gain_width_ = 0, gain_lines_ = 0, gain_filter_ = 0;
};

} // namespace gpu
