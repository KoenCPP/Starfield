// Starfield for the Windows console. Needs 24-bit colour (Windows Terminal, or the Windows 10+ console).
// Build as C++20:  cl /EHsc /std:c++latest /W4 /O2 starfield.cpp
// Arrow keys turn the view, Space accelerates in the view direction, Enter or Esc quits.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <numbers>
#include <optional>
#include <random>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <variant>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <conio.h>
#pragma comment(lib, "user32.lib")

// ---------- platform-independent part ----------

constexpr char kStarGlyph = 'o';
constexpr char kStreakGlyph = '.';

// World axes: x right, y down, z forward. One world unit = the width of one console cell.
struct Vec3
{
    double x{}, y{}, z{};
};

constexpr Vec3 operator+(Vec3 a, Vec3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
constexpr Vec3 operator-(Vec3 a, Vec3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
constexpr Vec3 operator*(Vec3 v, double s) { return { v.x * s, v.y * s, v.z * s }; }
constexpr double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
constexpr Vec3 cross(Vec3 a, Vec3 b)
{
    return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}
inline double length(Vec3 v) { return std::sqrt(dot(v, v)); }
inline Vec3 normalized(Vec3 v) { return v * (1.0 / length(v)); }

// A 3x3 matrix stored as its three columns: where the x, y and z axes end up.
struct Mat3
{
    Vec3 x{ 1, 0, 0 }, y{ 0, 1, 0 }, z{ 0, 0, 1 };
};

constexpr Vec3 operator*(const Mat3& m, Vec3 v) { return m.x * v.x + m.y * v.y + m.z * v.z; }
constexpr Mat3 operator*(const Mat3& a, const Mat3& b) { return { a * b.x, a * b.y, a * b.z }; }

// Multiplies by the transpose, which for a rotation is the inverse.
constexpr Vec3 transposeMul(const Mat3& m, Vec3 v) { return { dot(m.x, v), dot(m.y, v), dot(m.z, v) }; }

inline Mat3 rotationX(double a)   // pitch; positive looks up
{
    const double c = std::cos(a), s = std::sin(a);
    return { { 1, 0, 0 }, { 0, c, s }, { 0, -s, c } };
}

inline Mat3 rotationY(double a)   // yaw; positive turns right
{
    const double c = std::cos(a), s = std::sin(a);
    return { { c, 0, -s }, { 0, 1, 0 }, { s, 0, c } };
}

inline Mat3 orthonormalized(const Mat3& m)
{
    const Vec3 z = normalized(m.z);
    const Vec3 x = normalized(m.x - z * dot(m.x, z));
    return { x, cross(z, x), z };
}

// Moves `current` toward `target`; `tau` is the time constant in seconds.
inline double approach(double current, double target, double dt, double tau)
{
    return current + (target - current) * (1.0 - std::exp(-dt / tau));
}

struct Color
{
    float r{}, g{}, b{};   // linear light; 1.0 is full brightness
};

constexpr Color operator+(Color a, Color b) { return { a.r + b.r, a.g + b.g, a.b + b.b }; }
constexpr Color operator*(Color c, float s) { return { c.r * s, c.g * s, c.b * s }; }
constexpr float peak(Color c) { return std::max({ c.r, c.g, c.b }); }
constexpr Color mix(Color a, Color b, float t) { return a * (1.0f - t) + b * t; }

constexpr Color starColor(float temperature)   // 0 = blue-white, 0.5 = white, 1 = orange
{
    constexpr Color cool{ 0.35f, 0.55f, 1.00f };
    constexpr Color white{ 1.00f, 1.00f, 1.00f };
    constexpr Color warm{ 1.00f, 0.55f, 0.20f };
    return temperature < 0.5f ? mix(cool, white, temperature * 2.0f)
                              : mix(white, warm, temperature * 2.0f - 1.0f);
}

struct Size
{
    int rows{};
    int columns{};
    bool operator==(const Size&) const = default;
};

struct Point { int row{}, column{}; };

struct Cell
{
    char glyph{ ' ' };
    Color fg{};
    Color bg{};
};

struct Camera
{
    Vec3 position{};
    Mat3 orientation{};   // columns: the camera's right, down and forward, in world coordinates
};

struct Input
{
    double yaw{};     // -1 = left, +1 = right
    double pitch{};   // -1 = down, +1 = up
    bool thrust{};
};

struct Star
{
    Vec3 position{};
    float temperature{};
    float luminosity{};
    float twinklePhase{};
    float twinkleRate{};   // radians per second
};

struct Comet
{
    Vec3 position{};
    Vec3 velocity{};
    double age{};
    double lifetime{};     // age >= lifetime means dormant
    double dormantFor{};   // seconds until the next launch
};

struct Nebula
{
    Vec3 position{};
    double radius{};
    Color color{};
};

using Body = std::variant<Star, Comet, Nebula>;

class Starfield
{
public:
    Starfield(Size size, double cellAspect, std::size_t starCount)
        : m_cellAspect{ cellAspect }
        , m_gen{ std::random_device{}() }
    {
        resize(size);

        m_bodies.reserve(starCount + kNebulaClouds * kBlobsPerCloud + kComets);
        for (std::size_t i = 0; i < starCount; ++i)
            m_bodies.emplace_back(makeStar());
        for (std::size_t i = 0; i < kNebulaClouds; ++i)
            addNebulaCloud(kNebulaHues[i % kNebulaHues.size()]);
        for (std::size_t i = 0; i < kComets; ++i)
            m_bodies.emplace_back(Comet{ .dormantFor = uniform(2.0, 8.0) });
    }

    void resize(Size size)
    {
        m_size = size;
        m_width = size.columns;
        m_height = size.rows * m_cellAspect;
        m_focal = std::min(m_width, m_height);
        m_frame.assign(static_cast<std::size_t>(size.rows) * size.columns, Cell{});
    }

    void step(double dt, const Input& input)
    {
        m_time += dt;
        m_previousCamera = m_camera;
        moveCamera(dt, input);

        for (Body& body : m_bodies)
            std::visit([&](auto& b) { update(b, dt); }, body);

        std::fill(m_frame.begin(), m_frame.end(), Cell{});
        for (const Body& body : m_bodies)
            std::visit([&](const auto& b) { draw(b); }, body);
    }

    Size size() const { return m_size; }
    const std::vector<Cell>& frame() const { return m_frame; }

private:
    static constexpr double kViewDistance = 400.0;               // nothing is visible beyond this
    static constexpr double kWorldPeriod = 2.0 * kViewDistance;  // the world repeats with this period
    static constexpr double kNearPlane = 1.0;
    static constexpr double kCruiseSpeed = 60.0;                 // starting speed, world units per second
    static constexpr double kMaxSpeed = 360.0;
    static constexpr double kThrustAcceleration = 150.0;         // world units per second squared
    static constexpr double kTurnRate = 0.9;                     // radians per second
    static constexpr double kTurnTau = 0.15;
    static constexpr double kTwinkleDepth = 0.4;
    static constexpr double kCometTail = 0.4;                    // seconds of travel drawn as tail
    static constexpr Color kCometColor{ 1.6f, 2.2f, 2.5f };
    static constexpr std::size_t kNebulaClouds = 8;
    static constexpr std::size_t kBlobsPerCloud = 4;
    static constexpr std::size_t kComets = 2;
    static constexpr std::array<Color, 4> kNebulaHues{ {
        { 0.20f, 0.03f, 0.18f },
        { 0.02f, 0.16f, 0.20f },
        { 0.04f, 0.06f, 0.24f },
        { 0.24f, 0.07f, 0.03f },
    } };

    // ----- setup -----

    double uniform(double lo, double hi)
    {
        return std::uniform_real_distribution<double>{ lo, hi }(m_gen);
    }

    Vec3 randomPointInWorld()
    {
        const double h = kWorldPeriod / 2.0;
        return { uniform(-h, h), uniform(-h, h), uniform(-h, h) };
    }

    Star makeStar()
    {
        return Star{
            .position = randomPointInWorld(),
            .temperature = static_cast<float>(uniform(0.0, 1.0)),
            .luminosity = static_cast<float>(uniform(0.35, 1.0)),
            .twinklePhase = static_cast<float>(uniform(0.0, 2.0 * std::numbers::pi)),
            .twinkleRate = static_cast<float>(uniform(1.5, 8.0)),
        };
    }

    void addNebulaCloud(Color hue)
    {
        const Vec3 centre = randomPointInWorld();
        for (std::size_t i = 0; i < kBlobsPerCloud; ++i)
        {
            const Vec3 jitter{ uniform(-70.0, 70.0), uniform(-70.0, 70.0), uniform(-70.0, 70.0) };
            m_bodies.emplace_back(Nebula{
                .position = centre + jitter,
                .radius = uniform(60.0, 120.0),
                .color = hue * static_cast<float>(uniform(0.6, 1.0)),
            });
        }
    }

    // ----- camera -----

    void moveCamera(double dt, const Input& input)
    {
        m_yawRate = approach(m_yawRate, input.yaw * kTurnRate, dt, kTurnTau);
        m_pitchRate = approach(m_pitchRate, input.pitch * kTurnRate, dt, kTurnTau);

        // Turning changes only where the camera looks.
        const Mat3 turn = rotationY(m_yawRate * dt) * rotationX(m_pitchRate * dt);
        m_camera.orientation = orthonormalized(m_camera.orientation * turn);

        // Thrust changes where it travels: it pushes along the current view direction.
        if (input.thrust)
            m_velocity = m_velocity + m_camera.orientation.z * (kThrustAcceleration * dt);
        if (const double speed = length(m_velocity); speed > kMaxSpeed)
            m_velocity = m_velocity * (kMaxSpeed / speed);

        m_camera.position = m_camera.position + m_velocity * dt;
    }

    // Offset from the camera to the nearest copy of `position` in the repeating world.
    Vec3 offsetFromCamera(Vec3 position) const
    {
        const Vec3 d = position - m_camera.position;
        return { std::remainder(d.x, kWorldPeriod),
                 std::remainder(d.y, kWorldPeriod),
                 std::remainder(d.z, kWorldPeriod) };
    }

    static double fade(double distance)
    {
        const double t = std::clamp(1.0 - distance / kViewDistance, 0.0, 1.0);
        return t * t;
    }

    // ----- projection: camera space -> screen (world units) -> cell -----

    std::optional<Point> project(Vec3 p) const
    {
        if (p.z < kNearPlane)
            return std::nullopt;
        const double u = p.x / p.z * m_focal;
        const double v = p.y / p.z * m_focal;
        return toDevice(u + m_width / 2.0, v + m_height / 2.0);
    }

    std::optional<Point> toDevice(double xScreen, double yScreen) const
    {
        const double column = std::floor(xScreen);
        const double row = std::floor(yScreen / m_cellAspect);
        if (row < 0 || row >= m_size.rows || column < 0 || column >= m_size.columns)
            return std::nullopt;
        return Point{ static_cast<int>(row), static_cast<int>(column) };
    }

    // ----- per-kind behaviour -----

    void update(Star&, double) {}
    void update(Nebula&, double) {}

    void update(Comet& c, double dt)
    {
        if (c.age < c.lifetime)
        {
            c.position = c.position + c.velocity * dt;
            c.age += dt;
            if (c.age >= c.lifetime)
                c.dormantFor = uniform(4.0, 12.0);
            return;
        }

        c.dormantFor -= dt;
        if (c.dormantFor <= 0.0)
            launch(c);
    }

    void launch(Comet& c)
    {
        // Start and end are chosen in camera space, on opposite sides of the view.
        const double depth = uniform(0.4, 0.65) * kViewDistance;
        const double halfWidth = depth * (m_width / 2.0) / m_focal;
        const double halfHeight = depth * (m_height / 2.0) / m_focal;
        const double side = uniform(0.0, 1.0) < 0.5 ? -1.0 : 1.0;
        const Vec3 start{ side * halfWidth * 1.1, uniform(-0.7, 0.7) * halfHeight, depth };
        const Vec3 end{ -side * halfWidth * 1.1, uniform(-0.7, 0.7) * halfHeight,
                        depth + uniform(-0.1, 0.1) * kViewDistance };
        const double crossing = uniform(1.5, 3.0);

        const Mat3& toWorld = m_camera.orientation;
        c.position = m_camera.position + toWorld * start;
        c.velocity = toWorld * ((end - start) * (1.0 / crossing));
        c.age = 0.0;
        c.lifetime = crossing;
    }

    void draw(const Star& s)
    {
        const Vec3 offset = offsetFromCamera(s.position);
        const double distance = length(offset);
        if (distance >= kViewDistance)
            return;

        const auto to = project(transposeMul(m_camera.orientation, offset));
        if (!to)
            return;

        const double twinkle = 1.0 - kTwinkleDepth * (0.5 + 0.5 * std::sin(s.twinklePhase + s.twinkleRate * m_time));
        const Color color = starColor(s.temperature) * static_cast<float>(s.luminosity * twinkle * fade(distance));

        const Vec3 previousOffset = offset + (m_camera.position - m_previousCamera.position);
        if (const auto from = project(transposeMul(m_previousCamera.orientation, previousOffset)))
            streak(*from, *to, color * 0.5f);
        plot(*to, kStarGlyph, color);
    }

    void draw(const Comet& c)
    {
        if (c.age >= c.lifetime)
            return;

        constexpr int kSamples = 96;
        const double envelope = std::clamp(std::min(c.age, c.lifetime - c.age) / 0.3, 0.0, 1.0);
        for (int i = kSamples; i >= 0; --i)   // tail end first, head last
        {
            const double t = static_cast<double>(i) / kSamples;
            const Vec3 offset = c.position - c.velocity * (t * kCometTail) - m_camera.position;
            const auto p = project(transposeMul(m_camera.orientation, offset));
            if (!p)
                continue;
            const double brightness = envelope * fade(length(offset)) * (1.0 - t) * (1.0 - t);
            plot(*p, i == 0 ? kStarGlyph : kStreakGlyph, kCometColor * static_cast<float>(brightness));
        }
    }

    void draw(const Nebula& n)
    {
        const Vec3 offset = offsetFromCamera(n.position);
        const Vec3 p = transposeMul(m_camera.orientation, offset);

        // Fades out with distance, and also on approach, before the disc can swallow the screen.
        const double strength = fade(length(offset)) * std::clamp((p.z / n.radius - 1.0) / 1.5, 0.0, 1.0);
        if (strength <= 0.0)
            return;

        const double u = p.x / p.z * m_focal + m_width / 2.0;
        const double v = p.y / p.z * m_focal + m_height / 2.0;
        const double r = n.radius / p.z * m_focal;

        const int rowLo = static_cast<int>(std::max(0.0, std::floor((v - r) / m_cellAspect)));
        const int rowHi = static_cast<int>(std::min(m_size.rows - 1.0, std::floor((v + r) / m_cellAspect)));
        const int columnLo = static_cast<int>(std::max(0.0, std::floor(u - r)));
        const int columnHi = static_cast<int>(std::min(m_size.columns - 1.0, std::floor(u + r)));

        for (int row = rowLo; row <= rowHi; ++row)
        {
            for (int column = columnLo; column <= columnHi; ++column)
            {
                const double dx = (column + 0.5) - u;
                const double dy = (row + 0.5) * m_cellAspect - v;
                const double q = 1.0 - (dx * dx + dy * dy) / (r * r);
                if (q > 0.0)
                {
                    Cell& cell = cellAt({ row, column });
                    cell.bg = cell.bg + n.color * static_cast<float>(strength * q * q);
                }
            }
        }
    }

    // ----- drawing into the frame -----

    void streak(Point from, Point to, Color color)
    {
        const int dr = to.row - from.row;
        const int dc = to.column - from.column;
        const int steps = std::max(std::abs(dr), std::abs(dc));
        for (int i = 1; i < steps; ++i)
            plot({ from.row + dr * i / steps, from.column + dc * i / steps }, kStreakGlyph, color);
    }

    void plot(Point p, char glyph, Color color)
    {
        Cell& cell = cellAt(p);
        if (peak(color) > peak(cell.fg))
        {
            cell.glyph = glyph;
            cell.fg = color;
        }
    }

    Cell& cellAt(Point p)
    {
        return m_frame[static_cast<std::size_t>(p.row) * m_size.columns + p.column];
    }

    double m_cellAspect;
    Size m_size{};
    double m_width{};    // screen size in world units
    double m_height{};
    double m_focal{};    // distance from the eye to the screen
    Camera m_camera{};
    Camera m_previousCamera{};
    Vec3 m_velocity{ 0, 0, kCruiseSpeed };   // world axes; independent of where the camera looks
    double m_yawRate{};
    double m_pitchRate{};
    double m_time{};
    std::mt19937 m_gen;
    std::vector<Body> m_bodies;
    std::vector<Cell> m_frame;
};

// ---------- Windows console part ----------

void check(BOOL ok, const char* what)
{
    if (!ok)
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), what);
}

void writeText(HANDLE handle, std::string_view text)
{
    DWORD written{};
    check(WriteConsoleA(handle, text.data(), static_cast<DWORD>(text.size()), &written, nullptr),
          "WriteConsoleA");
}

// Turns on escape-sequence processing; restores the old mode on exit.
class OutputMode
{
public:
    explicit OutputMode(HANDLE handle)
        : m_handle{ handle }
    {
        check(GetConsoleMode(m_handle, &m_saved), "GetConsoleMode");
        const DWORD wanted = m_saved | ENABLE_PROCESSED_OUTPUT
                           | ENABLE_VIRTUAL_TERMINAL_PROCESSING | DISABLE_NEWLINE_AUTO_RETURN;
        check(SetConsoleMode(m_handle, wanted), "SetConsoleMode");
    }

    ~OutputMode()
    {
        SetConsoleMode(m_handle, m_saved);
    }

    OutputMode(const OutputMode&) = delete;
    OutputMode& operator=(const OutputMode&) = delete;

private:
    HANDLE m_handle;
    DWORD m_saved{};
};

// Switches to the terminal's second screen and hides the cursor; undoes both on exit.
class AlternateScreen
{
public:
    explicit AlternateScreen(HANDLE handle)
        : m_handle{ handle }
    {
        writeText(m_handle, "\x1b[?1049h\x1b[?25l");
    }

    ~AlternateScreen()
    {
        constexpr std::string_view restore = "\x1b[0m\x1b[?25h\x1b[?1049l";
        DWORD written{};
        WriteConsoleA(m_handle, restore.data(), static_cast<DWORD>(restore.size()), &written, nullptr);
    }

    AlternateScreen(const AlternateScreen&) = delete;
    AlternateScreen& operator=(const AlternateScreen&) = delete;

private:
    HANDLE m_handle;
};

class Console
{
public:
    Console()
        : m_handle{ openStdout() }
        , m_mode{ m_handle }
        , m_screen{ m_handle }
    {
    }

    Console(const Console&) = delete;
    Console& operator=(const Console&) = delete;

    Size querySize() const
    {
        CONSOLE_SCREEN_BUFFER_INFO info{};
        check(GetConsoleScreenBufferInfo(m_handle, &info), "GetConsoleScreenBufferInfo");
        return Size{ info.srWindow.Bottom - info.srWindow.Top + 1,
                     info.srWindow.Right - info.srWindow.Left + 1 };
    }

    double cellAspect() const
    {
        CONSOLE_FONT_INFO font{};
        if (!GetCurrentConsoleFont(m_handle, FALSE, &font))
            return 2.0;
        const COORD px = GetConsoleFontSize(m_handle, font.nFont);
        return (px.X > 0 && px.Y > 0) ? static_cast<double>(px.Y) / px.X : 2.0;
    }

    void present(const std::vector<Cell>& frame, Size size)
    {
        if (frame.size() != static_cast<std::size_t>(size.rows) * size.columns)
            return;

        m_out.clear();
        if (size != m_presented)
        {
            m_out += "\x1b[0m\x1b[2J";
            m_presented = size;
        }

        constexpr std::uint32_t kUnset = 0xFFFFFFFF;
        std::uint32_t fg = kUnset;
        std::uint32_t bg = kUnset;
        std::size_t i = 0;
        for (int row = 0; row < size.rows; ++row)
        {
            m_out += "\x1b[";
            m_out += std::to_string(row + 1);
            m_out += ";1H";
            for (int column = 0; column < size.columns; ++column, ++i)
            {
                const Cell& cell = frame[i];
                if (const std::uint32_t b = encode(cell.bg); b != bg)
                {
                    appendColor(m_out, "\x1b[48;2;", b);
                    bg = b;
                }
                if (cell.glyph != ' ')
                {
                    // A glyph shows the star's light on top of whatever glows behind it.
                    if (const std::uint32_t f = encode(cell.fg + cell.bg); f != fg)
                    {
                        appendColor(m_out, "\x1b[38;2;", f);
                        fg = f;
                    }
                }
                m_out += cell.glyph;
            }
        }
        writeText(m_handle, m_out);
    }

private:
    static HANDLE openStdout()
    {
        HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
        if (h == nullptr || h == INVALID_HANDLE_VALUE)
            throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "GetStdHandle");
        return h;
    }

    // Linear light -> 8 bits per channel, packed as 0x00RRGGBB.
    static std::uint32_t encode(Color c)
    {
        const auto channel = [](float x) {
            const float display = std::pow(std::clamp(x, 0.0f, 1.0f), 1.0f / 2.2f);
            return static_cast<std::uint32_t>(std::lround(display * 255.0f));
        };
        return (channel(c.r) << 16) | (channel(c.g) << 8) | channel(c.b);
    }

    static void appendColor(std::string& out, std::string_view prefix, std::uint32_t rgb)
    {
        out += prefix;
        out += std::to_string((rgb >> 16) & 0xFF);
        out += ';';
        out += std::to_string((rgb >> 8) & 0xFF);
        out += ';';
        out += std::to_string(rgb & 0xFF);
        out += 'm';
    }

    HANDLE m_handle;
    OutputMode m_mode;
    AlternateScreen m_screen;
    Size m_presented{};
    std::string m_out;
};

bool keyDown(int virtualKey)
{
    return (GetAsyncKeyState(virtualKey) & 0x8000) != 0;
}

Input readInput()
{
    Input input;
    input.yaw = (keyDown(VK_RIGHT) ? 1.0 : 0.0) - (keyDown(VK_LEFT) ? 1.0 : 0.0);
    input.pitch = (keyDown(VK_UP) ? 1.0 : 0.0) - (keyDown(VK_DOWN) ? 1.0 : 0.0);
    input.thrust = keyDown(VK_SPACE);
    return input;
}

void renderLoop(std::stop_token st, Console& console, Starfield& field)
{
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    constexpr auto kFrame = 16ms;
    constexpr double kMaxDt = 0.1;   // seconds; clamps the jump after a stall

    auto previous = Clock::now();
    auto next = previous + kFrame;

    while (!st.stop_requested())
    {
        const auto now = Clock::now();
        const double dt = std::min(std::chrono::duration<double>(now - previous).count(), kMaxDt);
        previous = now;

        const Size size = console.querySize();
        if (size.rows > 0 && size.columns > 0)
        {
            if (size != field.size())
                field.resize(size);

            field.step(dt, readInput());
            console.present(field.frame(), size);
        }

        next += kFrame;
        if (next < now)
            next = now + kFrame;
        std::this_thread::sleep_until(next);
    }
}

std::atomic<bool> g_quit{ false };

BOOL WINAPI onConsoleSignal(DWORD)
{
    g_quit = true;
    return TRUE;
}

void waitForQuit()
{
    using namespace std::chrono_literals;
    while (!g_quit)
    {
        if (!_kbhit())
        {
            std::this_thread::sleep_for(20ms);
            continue;
        }
        const int key = _getch();
        if (key == 0 || key == 0xE0)
            _getch();   // second half of an arrow or function key
        else if (key == '\r' || key == 27)
            g_quit = true;
    }
}

int main()
{
    try
    {
        check(SetConsoleCtrlHandler(onConsoleSignal, TRUE), "SetConsoleCtrlHandler");

        Console console;
        Starfield field{ console.querySize(), console.cellAspect(), 6000 };

        std::exception_ptr renderError;
        {
            std::jthread render{ [&](std::stop_token st) {
                try
                {
                    renderLoop(st, console, field);
                }
                catch (...)
                {
                    renderError = std::current_exception();
                    g_quit = true;
                }
            } };
            waitForQuit();
        }   // the render thread is joined here

        if (renderError)
            std::rethrow_exception(renderError);
    }
    catch (const std::exception& e)
    {
        std::cerr << "fatal: " << e.what() << '\n';
        return 1;
    }
    return 0;
}