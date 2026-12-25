// The few parts of Magick++ (ImageMagick 6) that tex3ds and mkbcfnt use, so that they build without ImageMagick.
// Reads PNG only (stb_image), composites "over", and resizes with the box filter; anything else throws.
// Written for BR3DS's builder; under the same licence as tex3ds (GPL-3.0-or-later).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
#include <sys/types.h>

#define MagickLibVersion 0x690
#define QuantumRange (Quantum (65535))

namespace Magick
{
typedef float Quantum;

struct PixelPacket
{
	Quantum red = 0, green = 0, blue = 0, opacity = 0;   // opacity: 0 is solid, as in ImageMagick 6
};

class Color
{
public:
	Color () = default;
	Color (Quantum r, Quantum g, Quantum b, Quantum o) { p.red = r, p.green = g, p.blue = b, p.opacity = o; }
	Color (const PixelPacket &q) : p (q) {}
	operator PixelPacket () const { return p; }
	Quantum redQuantum () const { return p.red; }
	Quantum greenQuantum () const { return p.green; }
	Quantum blueQuantum () const { return p.blue; }
	Quantum alphaQuantum () const { return p.opacity; }
	void redQuantum (Quantum v) { p.red = v; }
	void greenQuantum (Quantum v) { p.green = v; }
	void blueQuantum (Quantum v) { p.blue = v; }
	void alphaQuantum (Quantum v) { p.opacity = v; }
private:
	PixelPacket p;
};

class Geometry
{
public:
	Geometry (size_t w = 0, size_t h = 0, ssize_t x = 0, ssize_t y = 0) : w (w), h (h), x (x), y (y) {}
	size_t width () const { return w; }
	size_t height () const { return h; }
	ssize_t xOff () const { return x; }
	ssize_t yOff () const { return y; }
private:
	size_t w, h;
	ssize_t x, y;
};

enum FilterTypes
{
	UndefinedFilter, BartlettFilter, BesselFilter, BlackmanFilter, BohmanFilter, BoxFilter, CatromFilter, CosineFilter,
	CubicFilter, GaussianFilter, HammingFilter, HanningFilter, HermiteFilter, JincFilter, KaiserFilter, LagrangeFilter,
	LanczosFilter, LanczosRadiusFilter, LanczosSharpFilter, Lanczos2Filter, Lanczos2SharpFilter, MitchellFilter,
	ParzenFilter, PointFilter, QuadraticFilter, RobidouxFilter, RobidouxSharpFilter, SincFilter, SplineFilter,
	TriangleFilter, WelshFilter
};
enum CompositeOperator { OverCompositeOp };

class Image
{
public:
	Image () = default;
	Image (const Geometry &g, const Color &c) : w (g.width ()), h (g.height ()), px (w * h, PixelPacket (c)) {}
	explicit Image (const std::string &path);

	size_t columns () const { return w; }
	size_t rows () const { return h; }
	Geometry size () const { return Geometry (w, h); }
	void page (const Geometry &) {}
	void magick (const std::string &) {}
	std::string comment () const { return note; }
	void comment (const std::string &s) { note = s; }
	std::string fileName () const { return name; }
	void fileName (const std::string &s) { name = s; }
	std::string attribute (const std::string &) const { return note; }
	void attribute (const std::string &, const std::string &v) { note = v; }
	void filterType (FilterTypes f) { filter = f; }

	void composite (const Image &over, const Geometry &at, CompositeOperator op) { composite (over, at.xOff (), at.yOff (), op); }
	void composite (const Image &over, ssize_t x, ssize_t y, CompositeOperator);
	void resize (const Geometry &g);
	void crop (const Geometry &) { no ("crop"); }
	void trim () { no ("trim"); }
	void rotate (double) { no ("rotate"); }
	void flip () { no ("flip"); }
	void flop () { no ("flop"); }
	void write (const std::string &) { no ("write"); }

	size_t w = 0, h = 0;
	std::vector<PixelPacket> px;
private:
	[[noreturn]] static void no (const char *what) { throw std::runtime_error (std::string (what) + ": not in this build"); }
	std::string name, note;
	FilterTypes filter = UndefinedFilter;
};

// A window of an image. get() is a run of w * h pixels; sync() puts it back.
class Pixels
{
public:
	Pixels (Image &i) : img (i) {}
	PixelPacket *get (ssize_t x, ssize_t y, size_t w, size_t h)
	{
		if (x == 0 && w == img.w) { part = false; return img.px.data () + y * img.w; }
		part = true, gx = x, gy = y, gw = w, gh = h;
		buf.resize (w * h);
		for (size_t j = 0; j < h; ++j) std::copy_n (img.px.data () + (y + j) * img.w + x, w, buf.data () + j * w);
		return buf.data ();
	}
	void sync ()
	{
		if (!part) return;
		for (size_t j = 0; j < gh; ++j) std::copy_n (buf.data () + j * gw, gw, img.px.data () + (gy + j) * img.w + gx);
	}
private:
	Image &img;
	bool part = false;
	size_t gx = 0, gy = 0, gw = 0, gh = 0;
	std::vector<PixelPacket> buf;
};

inline void InitializeMagick (const char *) {}
}
