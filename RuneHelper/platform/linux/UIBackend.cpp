#include "platform/UIBackend.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <string>

#include <GLFW/glfw3.h>
#include <imgui.h>
#include <opencv2/core.hpp>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>

#include "common/Logger.h"
#include "platform/linux/LinuxHotkeys.h"
#include "ui/ImGuiStyleSetup.h"
#include "ui/UIDraw.h"
#include "ui/UIManager.h"

struct UIBackend::Impl
{
    GLFWwindow* window = nullptr;
    GLuint previewTexture = 0;
    UIManager* manager = nullptr;
    std::unique_ptr<LinuxHotkeys> hotkeys;
    bool running = false;
    std::chrono::steady_clock::time_point lastFrame{};

    float styledScale = 0.0f;
    int appliedUiScalePercent = kSystemUiScale;

    void ApplyScale();
    void ResizeForScale(float scale) const;
    void DispatchHotkeyAction(HotkeyAction action);
};

namespace
{
constexpr int kUnfocusedFrameIntervalMs = 100;

std::string UpperAscii(std::string text)
{
    for (char& ch : text)
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));

    return text;
}

std::string FunctionKeyName(int key)
{
    if (key >= GLFW_KEY_F1 && key <= GLFW_KEY_F25)
        return std::string("F").append(std::to_string(key - GLFW_KEY_F1 + 1));

    // Tolerate existing configs created with Win32 VK_F1..VK_F24 defaults.
    if (key >= 0x70 && key <= 0x87)
        return std::string("F").append(std::to_string(key - 0x70 + 1));

    return {};
}

const char* SpecialKeyName(int key)
{
    switch (key)
    {
    case GLFW_KEY_SPACE: return "Space";
    case GLFW_KEY_APOSTROPHE: return "'";
    case GLFW_KEY_COMMA: return ",";
    case GLFW_KEY_MINUS: return "-";
    case GLFW_KEY_PERIOD: return ".";
    case GLFW_KEY_SLASH: return "/";
    case GLFW_KEY_SEMICOLON: return ";";
    case GLFW_KEY_EQUAL: return "=";
    case GLFW_KEY_LEFT_BRACKET: return "[";
    case GLFW_KEY_BACKSLASH: return "\\";
    case GLFW_KEY_RIGHT_BRACKET: return "]";
    case GLFW_KEY_GRAVE_ACCENT: return "`";
    case GLFW_KEY_ESCAPE: return "Escape";
    case GLFW_KEY_ENTER: return "Enter";
    case GLFW_KEY_TAB: return "Tab";
    case GLFW_KEY_BACKSPACE: return "Backspace";
    case GLFW_KEY_INSERT: return "Insert";
    case GLFW_KEY_DELETE: return "Delete";
    case GLFW_KEY_RIGHT: return "Right";
    case GLFW_KEY_LEFT: return "Left";
    case GLFW_KEY_DOWN: return "Down";
    case GLFW_KEY_UP: return "Up";
    case GLFW_KEY_PAGE_UP: return "Page Up";
    case GLFW_KEY_PAGE_DOWN: return "Page Down";
    case GLFW_KEY_HOME: return "Home";
    case GLFW_KEY_END: return "End";
    case GLFW_KEY_CAPS_LOCK: return "Caps Lock";
    case GLFW_KEY_SCROLL_LOCK: return "Scroll Lock";
    case GLFW_KEY_NUM_LOCK: return "Num Lock";
    case GLFW_KEY_PRINT_SCREEN: return "Print Screen";
    case GLFW_KEY_PAUSE: return "Pause";
    case GLFW_KEY_LEFT_SHIFT: return "Left Shift";
    case GLFW_KEY_LEFT_CONTROL: return "Left Ctrl";
    case GLFW_KEY_LEFT_ALT: return "Left Alt";
    case GLFW_KEY_LEFT_SUPER: return "Left Super";
    case GLFW_KEY_RIGHT_SHIFT: return "Right Shift";
    case GLFW_KEY_RIGHT_CONTROL: return "Right Ctrl";
    case GLFW_KEY_RIGHT_ALT: return "Right Alt";
    case GLFW_KEY_RIGHT_SUPER: return "Right Super";
    case GLFW_KEY_MENU: return "Menu";
    case GLFW_KEY_KP_0: return "Num 0";
    case GLFW_KEY_KP_1: return "Num 1";
    case GLFW_KEY_KP_2: return "Num 2";
    case GLFW_KEY_KP_3: return "Num 3";
    case GLFW_KEY_KP_4: return "Num 4";
    case GLFW_KEY_KP_5: return "Num 5";
    case GLFW_KEY_KP_6: return "Num 6";
    case GLFW_KEY_KP_7: return "Num 7";
    case GLFW_KEY_KP_8: return "Num 8";
    case GLFW_KEY_KP_9: return "Num 9";
    case GLFW_KEY_KP_DECIMAL: return "Num .";
    case GLFW_KEY_KP_DIVIDE: return "Num /";
    case GLFW_KEY_KP_MULTIPLY: return "Num *";
    case GLFW_KEY_KP_SUBTRACT: return "Num -";
    case GLFW_KEY_KP_ADD: return "Num +";
    case GLFW_KEY_KP_ENTER: return "Num Enter";
    case GLFW_KEY_KP_EQUAL: return "Num =";
    default: return nullptr;
    }
}

}

void UIBackend::Impl::DispatchHotkeyAction(HotkeyAction action)
{
    switch (action)
    {
    case HotkeyAction::ToggleOcr: manager->EnqueueCommand(UICommand::ToggleOcr); break;
    case HotkeyAction::SingleSnapshot: manager->EnqueueCommand(UICommand::SingleSnapshot); break;
    case HotkeyAction::SelectRegion: manager->EnqueueCommand(UICommand::SelectRegion); break;
    }
}

UIBackend::UIBackend() : impl_(std::make_unique<Impl>()) {}

UIBackend::~UIBackend()
{
    Shutdown();
}

void UIBackend::Impl::ApplyScale()
{
    const int percent = manager->ConfigDraft().uiScalePercent;
    const bool manual = percent != kSystemUiScale;
    float scale = percent / 100.0f;
    if (!manual)
    {
        float xScale = 1.0f;
        float yScale = 1.0f;
        glfwGetWindowContentScale(window, &xScale, &yScale);
        scale = std::max({ 1.0f, xScale, yScale });
    }

    if (scale == styledScale && percent == appliedUiScalePercent)
        return;

    ImGuiStyle& style = ImGui::GetStyle();
    style = ImGuiStyle();
    ImGui::StyleColorsDark();
    ImGuiStyleSetup::ApplyRuneHelperStyle();
    style.ScaleAllSizes(scale);

    ImGuiIO& io = ImGui::GetIO();
#if IMGUI_VERSION_NUM >= 19200
    style.FontScaleDpi = scale;
#else
    io.FontGlobalScale = scale;

    // Rebuild the font atlas to avoid blurry scaled text.
    if (scale != styledScale)
    {
        ImGui_ImplOpenGL3_DestroyFontsTexture();
        io.FontDefault = nullptr;
        io.Fonts->Clear();
        ImGuiStyleSetup::AddFonts(scale);
        ImGui_ImplOpenGL3_CreateFontsTexture();
    }
#endif
    io.MouseDrawCursor = false;
    style.MouseCursorScale = scale;

    ResizeForScale(scale);
    styledScale = scale;
    appliedUiScalePercent = percent;
}

void UIBackend::Impl::ResizeForScale(float scale) const
{
    const float ratio = scale / (styledScale == 0.0f ? 1.0f : styledScale);
    if (ratio == 1.0f || glfwGetWindowAttrib(window, GLFW_MAXIMIZED))
        return;

    int width = 0;
    int height = 0;
    glfwGetWindowSize(window, &width, &height);
    glfwSetWindowSize(
        window,
        std::max(1, static_cast<int>(std::lround(width * ratio))),
        std::max(1, static_cast<int>(std::lround(height * ratio)))
    );
}

bool UIBackend::Init(UIManager* manager)
{
    impl_->manager = manager;

#ifdef GLFW_WAYLAND_LIBDECOR
    glfwInitHint(GLFW_WAYLAND_LIBDECOR, GLFW_WAYLAND_DISABLE_LIBDECOR);
#endif

    if (!glfwInit())
    {
        LOG_ERROR("Linux UI: glfwInit failed");
        return false;
    }

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);

#ifdef GLFW_WAYLAND_APP_ID
    glfwWindowHintString(GLFW_WAYLAND_APP_ID, "runehelper");
#endif
#ifdef GLFW_X11_CLASS_NAME
    glfwWindowHintString(GLFW_X11_CLASS_NAME, "runehelper");
    glfwWindowHintString(GLFW_X11_INSTANCE_NAME, "runehelper");
#endif

    impl_->window = glfwCreateWindow(UIDraw::kWindowWidth, UIDraw::kWindowHeight, "RuneHelper", nullptr, nullptr);

    if (!impl_->window)
    {
        LOG_ERROR("Linux UI: glfwCreateWindow failed");
        glfwTerminate();
        return false;
    }

    glfwMakeContextCurrent(impl_->window);
    glfwSwapInterval(0);

    if (const GLubyte* renderer = glGetString(GL_RENDERER))
        LOG_INFO("Linux UI: GL renderer " + std::string(reinterpret_cast<const char*>(renderer)));

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();

    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;

    impl_->styledScale = 0.0f;
    ImGuiStyleSetup::AddFonts();

    if (!ImGui_ImplGlfw_InitForOpenGL(impl_->window, true))
    {
        LOG_ERROR("Linux UI: ImGui GLFW backend init failed");
        Shutdown();
        return false;
    }

    if (!ImGui_ImplOpenGL3_Init("#version 130"))
    {
        LOG_ERROR("Linux UI: ImGui OpenGL backend init failed");
        Shutdown();
        return false;
    }

    impl_->hotkeys = CreateLinuxHotkeys();
    impl_->hotkeys->Init();

    impl_->running = true;
    LOG_INFO("Linux UI backend initialized");
    return true;
}

void UIBackend::Shutdown()
{
    impl_->running = false;

    UnregisterHotkeys();

    if (impl_->previewTexture && impl_->window)
    {
        glfwMakeContextCurrent(impl_->window);
        glDeleteTextures(1, &impl_->previewTexture);
        impl_->previewTexture = 0;
    }

    if (ImGui::GetCurrentContext())
    {
        ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplGlfw_Shutdown();
        ImGui::DestroyContext();
    }

    if (impl_->window)
    {
        glfwDestroyWindow(impl_->window);
        impl_->window = nullptr;
    }

    glfwTerminate();

    if (impl_->hotkeys)
    {
        impl_->hotkeys->Shutdown();
        impl_->hotkeys.reset();
    }
}

bool UIBackend::BeginFrame()
{
    if (!impl_->running || !impl_->window)
        return false;

    glfwPollEvents();

    if (impl_->hotkeys)
        impl_->hotkeys->Poll([this](HotkeyAction action) { impl_->DispatchHotkeyAction(action); });

    if (glfwWindowShouldClose(impl_->window))
    {
        impl_->running = false;
        return false;
    }

    if (glfwGetWindowAttrib(impl_->window, GLFW_ICONIFIED))
        return false;

    const auto now = std::chrono::steady_clock::now();

    const bool interactive = glfwGetWindowAttrib(impl_->window, GLFW_FOCUSED) || glfwGetWindowAttrib(impl_->window, GLFW_HOVERED);

    if (!interactive && now - impl_->lastFrame < std::chrono::milliseconds(kUnfocusedFrameIntervalMs))
        return false;

    impl_->lastFrame = now;

    impl_->ApplyScale();
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
    return true;
}

void UIBackend::EndFrame()
{
    if (!impl_->window)
        return;

    ImGui::Render();

    int width = 0;
    int height = 0;
    glfwGetFramebufferSize(impl_->window, &width, &height);
    glViewport(0, 0, width, height);
    glClearColor(0.08f, 0.08f, 0.08f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    glfwSwapBuffers(impl_->window);
}

bool UIBackend::IsRunning() const
{
    return impl_->running;
}

void UIBackend::Minimize()
{
    if (impl_->window)
        glfwIconifyWindow(impl_->window);
}

void UIBackend::RequestClose()
{
    impl_->running = false;

    if (impl_->window)
        glfwSetWindowShouldClose(impl_->window, GLFW_TRUE);
}

std::string UIBackend::HotkeyToString(int key) const
{
    if (key == 0)
        return "None";

    if (std::string name = FunctionKeyName(key); !name.empty())
        return name;

    if (const char* name = SpecialKeyName(key))
        return name;

    const char* glfwName = glfwGetKeyName(key, 0);
    if (glfwName && glfwName[0] != '\0')
        return UpperAscii(glfwName);

    return "Unknown";
}

bool UIBackend::CaptureNextHotkey(int& key)
{
    if (!impl_->window)
        return false;

    if (glfwGetKey(impl_->window, GLFW_KEY_ESCAPE) == GLFW_PRESS)
    {
        key = 0;
        return true;
    }

    for (int glfwKey = GLFW_KEY_SPACE; glfwKey <= GLFW_KEY_LAST; ++glfwKey)
    {
        if (glfwKey == GLFW_KEY_UNKNOWN || glfwKey == GLFW_KEY_ESCAPE)
            continue;

        if (glfwGetKey(impl_->window, glfwKey) == GLFW_PRESS)
        {
            key = glfwKey;
            return true;
        }
    }

    return false;
}

void UIBackend::RegisterHotkeys(int toggleOcrKey, int singleSnapshotKey, int selectRegionKey)
{
    if (!impl_->hotkeys)
        return;

    impl_->hotkeys->Register(toggleOcrKey, singleSnapshotKey, selectRegionKey);
}

void UIBackend::UnregisterHotkeys()
{
    if (!impl_->hotkeys)
        return;

    impl_->hotkeys->Unregister();
}

std::uintptr_t UIBackend::UpdatePreview(const cv::Mat& image)
{
    if (!impl_->window || image.empty() || image.type() != CV_8UC4 || !image.isContinuous())
        return 0;

    glfwMakeContextCurrent(impl_->window);
    GLint previous = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);

    if (!impl_->previewTexture)
        glGenTextures(1, &impl_->previewTexture);

    glBindTexture(GL_TEXTURE_2D, impl_->previewTexture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, image.cols, image.rows, 0, GL_BGRA, GL_UNSIGNED_BYTE, image.data);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous));
    return static_cast<std::uintptr_t>(impl_->previewTexture);
}
