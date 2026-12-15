#pragma once
#include "social.h"
#include <d2d1.h>
#include <dwrite.h>
#include <winrt/base.h>

namespace upc::social {
inline constexpr float PanelWidth = 964, PanelHeight = 1041;

enum class Button { Up, Down, Left, Right, Accept, Back, Exit, Erase };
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
    void tick();
    bool closed() const;
    bool dirty() const;
    void draw(ID2D1RenderTarget& target, IDWriteFactory& writer);

private:
    struct State;
    std::unique_ptr<State> state;
};
}
