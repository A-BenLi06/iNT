#include <windows.h>
#include "../src/display.hpp"
#undef GetCurrentTime  // winbase.h macro conflicts with IStoryboard::GetCurrentTime
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.ApplicationModel.Activation.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Graphics.Display.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.ViewManagement.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Controls.Primitives.h>
#include <winrt/Windows.UI.Xaml.Interop.h>
#include <winrt/Windows.UI.Xaml.Markup.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Text.h>
#include <string>

namespace iuwp {
int launch(const std::wstring& installed, const std::wstring& local,
           const std::wstring& cache, std::string& output, Display display);

using namespace winrt;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using Windows::ApplicationModel::Package;
using Windows::Storage::ApplicationData;
using Windows::UI::Text::FontWeights;

struct App : ApplicationT<App, Markup::IXamlMetadataProvider> {
    TextBlock output{nullptr};
    Button restart{nullptr};
    ProgressRing busy{nullptr};
    bool running = false;

    fire_and_forget execute() {
        if (running) co_return;
        auto lifetime = get_strong();
        running = true;
        restart.IsEnabled(false);
        busy.IsActive(true);
        output.Text(L"");
        apartment_context ui;
        auto installed = Package::Current().InstalledLocation().Path();
        auto local = ApplicationData::Current().LocalFolder().Path();
        auto cache = ApplicationData::Current().LocalCacheFolder().Path();
        auto bounds = Window::Current().Bounds();
        auto scale = Windows::Graphics::Display::DisplayInformation::GetForCurrentView().RawPixelsPerViewPixel();
        Display display{bounds.Width, bounds.Height, float(scale)};
        co_await resume_background();
        std::string text;
        int status = 125;
        try {
            status = launch(installed.c_str(), local.c_str(), cache.c_str(), text, display);
        } catch (std::exception const& e) {
            text += e.what();
        }
        co_await ui;
        if (text.empty()) text = std::to_string(status);
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
        auto compact = text.size() <= 72 && text.find('\n') == text.npos;
        output.FontSize(compact ? 36 : 18);
        output.FontWeight(compact ? FontWeights::SemiBold() : FontWeights::Normal());
        output.TextAlignment(compact ? TextAlignment::Center : TextAlignment::Left);
        output.Text(to_hstring(text));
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
            Grid surface;
            surface.Background(color(0xf4f7fc, 0x101824));
            surface.Padding({24, 20, 24, 20});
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
            restart.Click([this](auto&&, auto&&) { execute(); });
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
            window.Content(surface);
        }
        window.Activate();
        execute();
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
