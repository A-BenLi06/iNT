#include <windows.h>
#include "../src/pointer.hpp"
#undef GetCurrentTime  // winbase.h macro conflicts with IStoryboard::GetCurrentTime
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.ApplicationModel.Activation.h>
#include <winrt/Windows.Devices.Input.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Graphics.Display.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Input.h>
#include <winrt/Windows.UI.ViewManagement.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Controls.Primitives.h>
#include <winrt/Windows.UI.Xaml.Input.h>
#include <winrt/Windows.UI.Xaml.Interop.h>
#include <winrt/Windows.UI.Xaml.Markup.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Media.Imaging.h>
#include <winrt/Windows.UI.Text.h>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace iuwp {
int launch(const std::wstring& installed, const std::wstring& local,
           const std::wstring& cache, std::string& output, Display display, Present present,
           PollPointer pollPointer);

using namespace winrt;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using Windows::ApplicationModel::Package;
using Windows::Storage::ApplicationData;
using Windows::UI::Text::FontWeights;
using Windows::UI::Xaml::Media::Imaging::WriteableBitmap;

// One queue per launch. Replacing an unpainted frame needs no new dispatcher
// callback. Swap out the old buffer so it is freed outside the lock.
struct Frames {
    std::mutex mutex;
    std::optional<iuwp::Frame> pending;
    bool closed = false;

    bool submit(iuwp::Frame& frame) {
        std::lock_guard lock(mutex);
        if (closed) return false;
        if (pending) {
            std::swap(*pending, frame);
            return false;
        }
        pending.emplace(std::move(frame));
        return true;
    }

    std::optional<iuwp::Frame> take(bool finish) {
        std::lock_guard lock(mutex);
        if (closed) return {};
        closed = finish;
        return std::exchange(pending, std::nullopt);
    }
};

struct App : ApplicationT<App, Markup::IXamlMetadataProvider> {
    TextBlock output{nullptr};
    Grid root{nullptr};
    Grid surface{nullptr};
    Controls::Image image{nullptr};
    WriteableBitmap bitmap{nullptr};
    Button restart{nullptr};
    ProgressRing busy{nullptr};
    bool running = false;
    std::shared_ptr<PointerQueue> pointers;

    void cancelPointer() {
        if (!pointers) return;
        if (auto id = pointers->contact()) {
            pointers->push(IUWP_POINTER_CANCEL, *id);
            image.ReleasePointerCaptures();
        }
    }

    void pointerEvent(uint32_t phase, Input::PointerRoutedEventArgs const& args) {
        using Windows::Devices::Input::PointerDeviceType;
        if (!pointers || !bitmap) return;
        auto pointer = args.Pointer();
        auto id = pointer.PointerId();
        if (phase == IUWP_POINTER_CANCEL) {
            if (pointers->push(phase, id)) args.Handled(true);
            return;
        }
        bool press = phase == IUWP_POINTER_DOWN;
        auto active = pointers->contact();
        if (press ? active.has_value() : active != id) return;
        auto point = args.GetCurrentPoint(image);
        auto type = pointer.PointerDeviceType();
        if (press) {
            if (type == PointerDeviceType::Mouse) {
                if (!point.Properties().IsLeftButtonPressed()) return;
            } else if (type != PointerDeviceType::Touch || !point.Properties().IsPrimary()) return;
        } else if (type == PointerDeviceType::Mouse && !point.Properties().IsLeftButtonPressed()) {
            // Releasing the left button while another button is held is a move.
            phase = IUWP_POINTER_UP;
        }
        auto p = point.Position();
        auto position = mapPointer(image.ActualWidth(), image.ActualHeight(),
                                   bitmap.PixelWidth(), bitmap.PixelHeight(), p.X, p.Y, !press);
        if (!position) {
            if (!press) cancelPointer();
            return;
        }
        if (press && !image.CapturePointer(pointer)) return;
        bool accepted = pointers->push(phase, id, *position);
        if (!accepted || phase == IUWP_POINTER_UP) image.ReleasePointerCapture(pointer);
        if (accepted) args.Handled(true);
    }

    void showText(hstring const& text) {
        cancelPointer();
        image.Visibility(Visibility::Collapsed);
        image.Source(nullptr);
        bitmap = nullptr;
        surface.Visibility(Visibility::Visible);
        auto compact = text.size() <= 72 && std::wstring_view(text).find(L'\n') == std::wstring_view::npos;
        output.FontSize(compact ? 36 : 18);
        output.FontWeight(compact ? FontWeights::SemiBold() : FontWeights::Normal());
        output.TextAlignment(compact ? TextAlignment::Center : TextAlignment::Left);
        output.Text(text);
    }

    void refresh(Frames& frames, bool finish = false) {
        auto frame = frames.take(finish);
        if (!frame) return;
        try {
            auto pixels = uint64_t(frame->width) * frame->height;
            if (!pixels || pixels > UINT32_MAX / 4 || frame->bgra.size() != pixels * 4)
                throw hresult_invalid_argument();
            auto width = int32_t(frame->width), height = int32_t(frame->height);
            bool first = !bitmap;
            if (first || bitmap.PixelWidth() != width || bitmap.PixelHeight() != height) {
                cancelPointer();
                bitmap = WriteableBitmap(width, height);
                image.Source(bitmap);
            }
            auto buffer = bitmap.PixelBuffer();
            if (buffer.Length() != frame->bgra.size()) throw hresult_invalid_argument();
            std::memcpy(buffer.data(), frame->bgra.data(), frame->bgra.size());
            bitmap.Invalidate();
            if (first) {
                surface.Visibility(Visibility::Collapsed);
                image.Visibility(Visibility::Visible);
                busy.IsActive(false);
            }
        } catch (...) {
            frames.take(true);
            showText(to_message());
            busy.IsActive(false);
        }
    }

    fire_and_forget execute() {
        if (running) co_return;
        auto lifetime = get_strong();
        running = true;
        restart.IsEnabled(false);
        busy.IsActive(true);
        showText(L"");
        apartment_context ui;
        auto installed = Package::Current().InstalledLocation().Path();
        auto local = ApplicationData::Current().LocalFolder().Path();
        auto cache = ApplicationData::Current().LocalCacheFolder().Path();
        // Activation can still report the splash screen's bounds. Take the
        // measured XAML client area after the root has joined the visual tree.
        auto scale = Windows::Graphics::Display::DisplayInformation::GetForCurrentView().RawPixelsPerViewPixel();
        Display display{float(root.ActualWidth()), float(root.ActualHeight()), float(scale)};
        pointers = std::make_shared<PointerQueue>();
        PollPointer poll = [queue = pointers] { return queue->poll(); };
        auto frames = std::make_shared<Frames>();
        Present present = [frames, weak = get_weak(), dispatcher = Window::Current().Dispatcher()](iuwp::Frame frame) {
            if (!frames->submit(frame)) return;
            dispatcher.RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal, [weak, frames] {
                if (auto app = weak.get()) app->refresh(*frames);
            });
        };
        co_await resume_background();
        std::string text;
        int status = 125;
        try {
            status = launch(installed.c_str(), local.c_str(), cache.c_str(), text, display,
                            std::move(present), std::move(poll));
        } catch (hresult_error const& e) {
            text += to_string(e.message());
        } catch (std::exception const& e) {
            text += e.what();
        }
        try {
            co_await ui;
        } catch (hresult_error const&) {
            // The window dispatcher may have shut down during guest execution.
            frames->take(true);
            co_return;
        }
        // The continuation may run before the last queued callback. Drain
        // once and retire this launch before the restart button is enabled.
        refresh(*frames, true);
        cancelPointer();
        pointers.reset();
        if (status || (!bitmap && output.Text().empty())) {
            while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
            if (text.empty()) text = std::to_string(status);
            showText(to_hstring(text));
        }
        busy.IsActive(false);
        restart.IsEnabled(true);
        running = false;
    }

    void OnLaunched(Windows::ApplicationModel::Activation::LaunchActivatedEventArgs const&) {
        auto window = Window::Current();
        if (!output) {
            using namespace Windows::UI::ViewManagement;
            ApplicationView::PreferredLaunchViewSize({520, 340});
            ApplicationView::PreferredLaunchWindowingMode(ApplicationViewWindowingMode::PreferredLaunchViewSize);
            bool dark = RequestedTheme() == ApplicationTheme::Dark;
            auto color = [dark](uint32_t light, uint32_t night) {
                auto c = dark ? night : light;
                return Media::SolidColorBrush(Windows::UI::Color{
                    255, uint8_t(c >> 16), uint8_t(c >> 8), uint8_t(c)});
            };
            root = Grid();
            root.Background(color(0xf4f7fc, 0x101824));
            image = Controls::Image();
            image.Stretch(Media::Stretch::Uniform);
            image.Visibility(Visibility::Collapsed);
            auto handler = [weak = get_weak()](uint32_t phase) {
                return [weak, phase](auto&&, auto const& args) {
                    if (auto app = weak.get()) app->pointerEvent(phase, args);
                };
            };
            image.PointerPressed(handler(IUWP_POINTER_DOWN));
            image.PointerMoved(handler(IUWP_POINTER_MOVE));
            image.PointerReleased(handler(IUWP_POINTER_UP));
            image.PointerCanceled(handler(IUWP_POINTER_CANCEL));
            image.PointerCaptureLost(handler(IUWP_POINTER_CANCEL));
            image.SizeChanged([weak = get_weak()](auto&&, auto&&) {
                if (auto app = weak.get()) app->cancelPointer();
            });
            root.Children().Append(image);
            surface = Grid();
            surface.Padding({24, 20, 24, 20});
            root.Children().Append(surface);
            auto accent = color(0x1550a0, 0x92c5ff);
            SymbolIcon mark(Symbol::Play);
            mark.Foreground(accent);
            mark.VerticalAlignment(VerticalAlignment::Top);
            mark.HorizontalAlignment(HorizontalAlignment::Left);
            mark.Margin({0, 8, 0, 0});
            surface.Children().Append(mark);
            TextBlock name;
            name.Text(Package::Current().DisplayName());
            name.Foreground(accent);
            name.FontSize(16);
            name.FontWeight(FontWeights::SemiBold());
            name.VerticalAlignment(VerticalAlignment::Top);
            name.Margin({32, 6, 56, 0});
            name.TextTrimming(TextTrimming::CharacterEllipsis);
            surface.Children().Append(name);

            restart = Button();
            restart.Content(SymbolIcon(Symbol::Refresh));
            restart.Background(color(0xe3edfb, 0x22344c));
            restart.Foreground(accent);
            restart.CornerRadius({8, 8, 8, 8});
            restart.Height(38);
            restart.Width(44);
            restart.HorizontalAlignment(HorizontalAlignment::Right);
            restart.VerticalAlignment(VerticalAlignment::Top);
            restart.Click([weak = get_weak()](auto&&, auto&&) {
                if (auto app = weak.get()) app->execute();
            });
            surface.Children().Append(restart);

            output = TextBlock();
            output.Foreground(color(0x112343, 0xedf4ff));
            output.TextWrapping(TextWrapping::Wrap);
            output.IsTextSelectionEnabled(true);
            ScrollViewer scroll;
            scroll.Margin({0, 50, 0, 32});
            scroll.VerticalContentAlignment(VerticalAlignment::Center);
            scroll.HorizontalContentAlignment(HorizontalAlignment::Stretch);
            scroll.Content(output);
            surface.Children().Append(scroll);
            busy = ProgressRing();
            surface.Children().Append(busy);
            root.Loaded([weak = get_weak()](auto&&, auto&&) {
                if (auto app = weak.get()) app->execute();
            });
            window.Content(root);
        } else {
            execute();
        }
        window.Activate();
    }

    Markup::IXamlType GetXamlType(Interop::TypeName const&) { return nullptr; }
    Markup::IXamlType GetXamlType(hstring const&) { return nullptr; }
    com_array<Markup::XmlnsDefinition> GetXmlnsDefinitions() { return {}; }
};
} // namespace iuwp

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    winrt::Windows::UI::Xaml::Application::Start([](auto&&) { winrt::make<iuwp::App>(); });
    return 0;
}
