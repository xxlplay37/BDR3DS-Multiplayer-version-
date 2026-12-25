// See Magick++.h.
#include "Magick++.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_WINDOWS_UTF8
#include "stb_image.h"

namespace Magick
{
Image::Image (const std::string &path) : name (path)
{
	int iw = 0, ih = 0, n = 0;
	unsigned char *d = stbi_load (path.c_str (), &iw, &ih, &n, 4);
	if (!d) throw std::runtime_error (path + ": " + stbi_failure_reason ());
	w = iw, h = ih;
	px.resize (w * h);
	for (size_t i = 0; i < w * h; ++i)
	{
		px[i].red     = d[4 * i] * 257.f;
		px[i].green   = d[4 * i + 1] * 257.f;
		px[i].blue    = d[4 * i + 2] * 257.f;
		px[i].opacity = 65535.f - d[4 * i + 3] * 257.f;
	}
	stbi_image_free (d);
}

void Image::composite (const Image &over, ssize_t x, ssize_t y, CompositeOperator)
{
	for (ssize_t j = 0; j < (ssize_t)over.h; ++j)
		for (ssize_t i = 0; i < (ssize_t)over.w; ++i)
		{
			if (x + i < 0 || y + j < 0 || x + i >= (ssize_t)w || y + j >= (ssize_t)h) continue;
			const PixelPacket &s = over.px[j * over.w + i];
			PixelPacket &d       = px[(y + j) * w + x + i];
			const double sa = 1. - s.opacity / 65535., da = 1. - d.opacity / 65535., a = sa + da - sa * da;
			const auto mix = [&](Quantum p, Quantum q) -> Quantum { return a > 0. ? (sa * p + (1. - sa) * da * q) / a : 0.; };
			d.red = mix (s.red, d.red), d.green = mix (s.green, d.green), d.blue = mix (s.blue, d.blue);
			d.opacity = 65535. * (1. - a);
		}
}

void Image::resize (const Geometry &g)
{
	const size_t nw = g.width (), nh = g.height (), kx = nw ? w / nw : 0, ky = nh ? h / nh : 0;
	if (filter != BoxFilter || kx * nw != w || ky * nh != h) no ("resizing other than to a whole fraction with -m box");
	// across, then down, as ImageMagick does
	const auto pass = [](const std::vector<PixelPacket> &in, size_t iw, size_t ow, size_t oh, size_t k, bool across) {
		std::vector<PixelPacket> out (ow * oh);
		for (size_t j = 0; j < oh; ++j)
			for (size_t i = 0; i < ow; ++i)
			{
				double r = 0, gr = 0, b = 0, a = 0;
				for (size_t n = 0; n < k; ++n)
				{
					const PixelPacket &p = across ? in[j * iw + i * k + n] : in[(j * k + n) * iw + i];
					const double q       = 1. - p.opacity / 65535.;   // colours count as much as they show
					r += q * p.red, gr += q * p.green, b += q * p.blue, a += q;
				}
				PixelPacket &o = out[j * ow + i];
				if (a > 0.) o.red = r / a, o.green = gr / a, o.blue = b / a;
				o.opacity = 65535. * (1. - a / k);
			}
		return out;
	};
	px = pass (pass (px, w, nw, h, kx, true), nw, nw, nh, ky, false);
	w = nw, h = nh;
}
}
