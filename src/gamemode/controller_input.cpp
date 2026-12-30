#include "controller_input.hpp"
#include <QDebug>
#include <SDL3/SDL.h>

namespace
{
constexpr int StickThreshold = 16000;  // of 32767: well past a worn stick's drift
constexpr qint64 FirstRepeatMs = 400, RepeatMs = 110;
}

ControllerInput::ControllerInput(QObject *parent) : QObject(parent)
{
    // Events while another window (the game) has the keyboard, and no SDL video or audio.
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    if (!SDL_Init(SDL_INIT_GAMEPAD))
    {
        qWarning("Game Mode: no controllers (SDL: %s)", SDL_GetError());
        return;
    }
    m_ready = true;
    connect(&m_timer, &QTimer::timeout, this, &ControllerInput::poll);
    m_timer.start(16);
}

ControllerInput::~ControllerInput()
{
    if (!m_ready)
        return;
    for (void *pad : std::as_const(m_pads))
        SDL_CloseGamepad(static_cast<SDL_Gamepad *>(pad));
    SDL_Quit();
}

void ControllerInput::press(Action action, bool repeatable)
{
    emit this->action(action);
    if (repeatable)
    {
        m_held = action;
        m_heldFor.restart();
        m_nextRepeat = FirstRepeatMs;
    }
}

void ControllerInput::release(Action action)
{
    if (m_held == action)
        m_held = -1;
}

void ControllerInput::poll()
{
    SDL_Event event;
    while (SDL_PollEvent(&event))
    {
        switch (event.type)
        {
        case SDL_EVENT_GAMEPAD_ADDED:
            if (SDL_Gamepad *pad = SDL_OpenGamepad(event.gdevice.which))
            {
                m_pads.insert(event.gdevice.which, pad);
                m_name = QString::fromUtf8(SDL_GetGamepadName(pad));
                emit connectedChanged();
            }
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            if (void *pad = m_pads.take(event.gdevice.which))
            {
                SDL_CloseGamepad(static_cast<SDL_Gamepad *>(pad));
                m_held = -1;
                emit connectedChanged();
            }
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP:
        {
            const bool down = event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
            int mapped = -1;
            bool repeatable = false;
            switch (event.gbutton.button)
            {
            case SDL_GAMEPAD_BUTTON_DPAD_UP: mapped = Up; repeatable = true; break;
            case SDL_GAMEPAD_BUTTON_DPAD_DOWN: mapped = Down; repeatable = true; break;
            case SDL_GAMEPAD_BUTTON_DPAD_LEFT: mapped = Left; repeatable = true; break;
            case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: mapped = Right; repeatable = true; break;
            case SDL_GAMEPAD_BUTTON_SOUTH: mapped = Accept; break;
            case SDL_GAMEPAD_BUTTON_EAST: mapped = Back; break;
            case SDL_GAMEPAD_BUTTON_NORTH: mapped = Options; break;
            case SDL_GAMEPAD_BUTTON_GUIDE: mapped = Menu; break;
            case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: mapped = PreviousTab; break;
            case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: mapped = NextTab; break;
            case SDL_GAMEPAD_BUTTON_BACK: m_backHeld = down; break;
            case SDL_GAMEPAD_BUTTON_START: m_startHeld = down; break;
            default: break;
            }
            // Pads whose Guide button the system keeps (or that have none): View + Menu together.
            if (down && m_backHeld && m_startHeld)
                emit action(Menu);
            if (mapped < 0)
                break;
            if (down)
                press(Action(mapped), repeatable);
            else
                release(Action(mapped));
            break;
        }
        case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        {
            if (event.gaxis.axis != SDL_GAMEPAD_AXIS_LEFTX && event.gaxis.axis != SDL_GAMEPAD_AXIS_LEFTY)
                break;
            const int value = event.gaxis.value;
            const int direction = value > StickThreshold ? 1 : value < -StickThreshold ? -1 : 0;
            int &current = event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX ? m_stickX : m_stickY;
            if (direction == current)
                break;
            const bool horizontal = event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX;
            if (current)
                release(horizontal ? (current > 0 ? Right : Left) : (current > 0 ? Down : Up));
            current = direction;
            if (direction)
                press(horizontal ? (direction > 0 ? Right : Left) : (direction > 0 ? Down : Up), true);
            break;
        }
        default:
            break;
        }
    }
    if (m_held >= 0 && m_heldFor.elapsed() >= m_nextRepeat)
    {
        emit action(Action(m_held));
        m_nextRepeat += RepeatMs;
    }
}
