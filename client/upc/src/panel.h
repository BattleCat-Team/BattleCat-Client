#pragma once
#include "social.h"
#include <d2d1.h>
#include <dwrite.h>
#include <winrt/base.h>

// The console-style Social panel. It only knows about its own coordinates and abstract
// buttons; overlay.cpp puts it on screen. All calls come from the render thread.
namespace upc::social {
/// The layout is drawn on a 964 x 1041 canvas that is scaled to the game's height.
inline constexpr float PanelWidth = 964, PanelHeight = 1041;

enum class Button { Up, Down, Left, Right, Accept, Back, Exit, Erase };
/// Which prompts the footer shows.
enum class Device { Keyboard, Xbox, PlayStation };

class Panel {
public:
    explicit Panel(std::shared_ptr<Session> session);
    ~Panel();
    void press(Button button);
    void type(wchar_t character);
    void point(float x, float y);
    void click(float x, float y);
    void scroll(float amount);
    void set_device(Device device);
    /// Collects server replies and refreshes the roster every few seconds.
    void tick();
    bool closed() const;
    /// True when the next draw would differ from the last one.
    bool dirty() const;
    void draw(ID2D1RenderTarget& target, IDWriteFactory& writer);

private:
    struct State;
    std::unique_ptr<State> state;
};
}
