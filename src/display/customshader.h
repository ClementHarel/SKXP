/*
** customshader.h
**
** Sénarium fork: fragment shaders written in Ruby, applied to a Sprite
** (Sprite#shader=) or to everything a Viewport draws (Viewport#shader=).
**
** mkxp is free software: you can redistribute it and/or modify
** it under the terms of the GNU General Public License as published by
** the Free Software Foundation, either version 2 of the License, or
** (at your option) any later version.
*/

#ifndef CUSTOMSHADER_H
#define CUSTOMSHADER_H

#include "gl-util.h"
#include "etc-internal.h"
#include "quad.h"
#include "shader.h"

#include <map>
#include <string>
#include <vector>

class Bitmap;

/* One linked variant (viewport or sprite) of a user shader. ShaderBase gives
 * projMat / texSizeInv / translation, and lets Bitmap::bindTex() set the size. */
class CustomProgram : public ShaderBase
{
public:
	struct Uniform { GLint loc; GLenum type; GLint size; };

	CustomProgram();
	bool build(const std::string &vert, const std::string &frag, std::string &err);
	void setSpriteMat(const float m[16]);
	void bindUserTexture(GLint loc, unsigned unit, TEX::ID id);

	GLint u_spriteMat, u_tex, u_time, u_resolution, u_opacity, u_srcRect;
	std::map<std::string, Uniform> uniforms;
};

/* Fragment source contract (both kinds):
 *   uniform sampler2D tex;      the sprite bitmap, or the viewport contents
 *   uniform float     time;     seconds since the shader was created (or set by Ruby)
 *   uniform vec2      resolution; size in pixels of tex's useful area
 *   varying vec2      v_uv;     0..1 inside that area, origin top-left
 *   uniform float     opacity;  sprite opacity (1.0 for viewports)
 *   uniform vec4      srcRect;  sprite src_rect in uv of the whole bitmap (0,0,1,1 for viewports)
 * plus every uniform the source declares, set with Shader#set. */
class CustomShader
{
public:
	enum Kind { ViewportKind = 0, SpriteKind = 1 };

	/* Compiles the viewport variant at once so errors surface in Shader.new;
	 * throws Exception(MKXPError) with the GL log. */
	CustomShader(const std::string &fragSource);
	~CustomShader();

	void setFloats(const std::string &name, const std::vector<float> &values);
	void setTexture(const std::string &name, Bitmap *bitmap);
	void clearTexture(const std::string &name);

	void setTime(float t) { timeOverride = t; hasTimeOverride = true; }
	float getTime() const;

	/* Draws the viewport pass: `content` holds the region, drawn back at `rect`
	 * (screen pixels) with blending off. Render target must be bound. */
	void drawViewport(TEXFBO &content, const IntRect &rect);

	/* Binds the sprite variant and its uniforms; the caller then binds the
	 * bitmap texture (Bitmap::bindTex) and draws its quad. Returns the program
	 * so the caller can set the sprite matrix. */
	CustomProgram &bindSprite(const float spriteMat[16], float opacity,
	                          const Vec2i &bitmapSize, const FloatRect &srcRect);

	/* Scratch texture of exactly w x h, owned by this shader (viewport pass). */
	TEXFBO &scratch(int w, int h);

	bool isUsable() const { return usable; }

private:
	CustomProgram &program(Kind kind);
	void applyCommon(CustomProgram &prog, const Vec2 &resolution, float opacity, const Vec4 &srcRect);

	struct Value
	{
		std::vector<float> floats;
		Bitmap *bitmap;
		Value() : bitmap(0) {}
	};

	std::string source;
	CustomProgram *programs[2];
	std::map<std::string, Value> values;
	int startFrame;
	float timeOverride;
	bool hasTimeOverride;
	bool usable;
	TEXFBO scratchTex;
	Quad quad;
};

#endif // CUSTOMSHADER_H
