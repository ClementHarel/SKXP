/*
** customshader.cpp
**
** Sénarium fork: fragment shaders written in Ruby (see customshader.h).
**
** mkxp is free software: you can redistribute it and/or modify
** it under the terms of the GNU General Public License as published by
** the Free Software Foundation, either version 2 of the License, or
** (at your option) any later version.
*/

#include "customshader.h"

#include "bitmap.h"
#include "exception.h"
#include "gl-fun.h"
#include "glstate.h"
#include "graphics.h"
#include "sharedstate.h"
#include "shader.h"

// défini dans gl/shader.cpp (common.h.xxd n'est inclus qu'une fois, sinon double définition au lien)
#include <stddef.h>
#include <stdint.h>
extern const uint8_t mkxp_shader_common_h[];
extern const size_t mkxp_shader_common_h_len;

#include <cstring>

CustomProgram::CustomProgram()
    : u_spriteMat(-1), u_tex(-1), u_time(-1), u_resolution(-1), u_opacity(-1), u_srcRect(-1)
{}

static bool compileStage(GLuint sh, const std::string &src, const char *what, std::string &err)
{
	const GLchar *s = src.c_str();
	GLint len = (GLint)src.size();
	gl.ShaderSource(sh, 1, &s, &len);
	gl.CompileShader(sh);
	GLint ok = 0;
	gl.GetShaderiv(sh, GL_COMPILE_STATUS, &ok);
	if (ok)
		return true;
	GLint ll = 0;
	gl.GetShaderiv(sh, GL_INFO_LOG_LENGTH, &ll);
	std::string log(ll > 0 ? ll : 1, '\0');
	gl.GetShaderInfoLog(sh, log.size(), 0, &log[0]);
	err = std::string(what) + ": " + log;
	return false;
}

bool CustomProgram::build(const std::string &vert, const std::string &frag, std::string &err)
{
	if (!compileStage(vertShader, vert, "vertex", err) || !compileStage(fragShader, frag, "fragment", err))
		return false;

	gl.AttachShader(program, vertShader);
	gl.AttachShader(program, fragShader);
	gl.BindAttribLocation(program, Position, "position");
	gl.BindAttribLocation(program, TexCoord, "texCoord");
	gl.BindAttribLocation(program, Color, "color");
	gl.LinkProgram(program);

	GLint ok = 0;
	gl.GetProgramiv(program, GL_LINK_STATUS, &ok);
	if (!ok)
	{
		GLint len = 0;
		gl.GetProgramiv(program, GL_INFO_LOG_LENGTH, &len);
		std::string log(len > 0 ? len : 1, '\0');
		gl.GetProgramInfoLog(program, log.size(), 0, &log[0]);
		err = "link: " + log;
		return false;
	}

	ShaderBase::init();
	u_spriteMat  = gl.GetUniformLocation(program, "spriteMat");
	u_tex        = gl.GetUniformLocation(program, "tex");
	u_time       = gl.GetUniformLocation(program, "time");
	u_resolution = gl.GetUniformLocation(program, "resolution");
	u_opacity    = gl.GetUniformLocation(program, "opacity");
	u_srcRect    = gl.GetUniformLocation(program, "srcRect");

	/* Every active uniform, so Shader#set converts to the declared type */
	GLint count = 0;
	gl.GetProgramiv(program, GL_ACTIVE_UNIFORMS, &count);
	for (GLint i = 0; i < count; ++i)
	{
		char name[256];
		GLsizei nlen = 0;
		Uniform u;
		gl.GetActiveUniform(program, i, sizeof(name), &nlen, &u.size, &u.type, name);
		std::string n(name, nlen);
		size_t br = n.find('[');
		if (br != std::string::npos)
			n = n.substr(0, br);
		u.loc = gl.GetUniformLocation(program, n.c_str());
		uniforms[n] = u;
	}

	initialized = true;
	return true;
}

void CustomProgram::setSpriteMat(const float m[16])
{
	if (u_spriteMat >= 0)
		gl.UniformMatrix4fv(u_spriteMat, 1, GL_FALSE, m);
}

void CustomProgram::bindUserTexture(GLint loc, unsigned unit, TEX::ID id)
{
	setTexUniform(loc, unit, id);
}

/* -------------------------------------------------------------- sources */

static std::string prelude(bool fragment)
{
	std::string s;
	if (gl.glsles)
		s += "#define GLSLES\n";
	if (fragment)
		s += "#define FRAGMENT_SHADER\n";
	s.append((const char *)mkxp_shader_common_h, mkxp_shader_common_h_len);
	if (fragment && gl.glsles)
		s += "#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#endif\n";
	return s;
}

static const char vertViewport[] =
	"uniform mat4 projMat;\n"
	"uniform vec2 texSizeInv;\n"
	"uniform vec2 translation;\n"
	"attribute vec2 position;\n"
	"attribute vec2 texCoord;\n"
	"varying vec2 v_uv;\n"
	"void main() {\n"
	"  gl_Position = projMat * vec4(position + translation, 0.0, 1.0);\n"
	"  v_uv = texCoord * texSizeInv;\n"
	"}\n";

/* Sprite: v_uv is local to src_rect, v_texUV is the real texture coordinate */
static const char vertSprite[] =
	"uniform mat4 projMat;\n"
	"uniform mat4 spriteMat;\n"
	"uniform vec2 texSizeInv;\n"
	"uniform vec4 srcRect;\n"
	"attribute vec2 position;\n"
	"attribute vec2 texCoord;\n"
	"varying vec2 v_uv;\n"
	"void main() {\n"
	"  gl_Position = projMat * spriteMat * vec4(position, 0.0, 1.0);\n"
	"  vec2 t = texCoord * texSizeInv;\n"
	"  v_uv = (t - srcRect.xy) / srcRect.zw;\n"
	"}\n";

/* Declarations + helper library given to every user shader. For sprites,
 * texture2D(tex, uv) is remapped so uv stays local to src_rect. */
static const char fragHeader[] =
	"uniform sampler2D tex;\n"
	"uniform float time;\n"
	"uniform vec2 resolution;\n"
	"uniform float opacity;\n"
	"uniform vec4 srcRect;\n"
	"varying vec2 v_uv;\n"
	"vec4 snr_tex(sampler2D s, vec2 uv) { return texture2D(s, uv); }\n"
	"vec4 TEX(vec2 uv) { return texture2D(tex, srcRect.xy + clamp(uv, 0.0, 1.0) * srcRect.zw); }\n"
	"float hash11(float p){ p=fract(p*.1031); p*=p+33.33; p*=p+p; return fract(p); }\n"
	"float hash21(vec2 p){ vec3 p3=fract(vec3(p.xyx)*.1031); p3+=dot(p3,p3.yzx+33.33); return fract((p3.x+p3.y)*p3.z); }\n"
	"vec2  hash22(vec2 p){ vec3 p3=fract(vec3(p.xyx)*vec3(.1031,.1030,.0973)); p3+=dot(p3,p3.yzx+33.33); return fract((p3.xx+p3.yz)*p3.zy); }\n"
	"float vnoise(vec2 p){ vec2 i=floor(p), f=fract(p); f=f*f*(3.-2.*f);\n"
	"  return mix(mix(hash21(i),hash21(i+vec2(1.,0.)),f.x), mix(hash21(i+vec2(0.,1.)),hash21(i+vec2(1.,1.)),f.x), f.y); }\n"
	"float fbm(vec2 p){ float s=0., a=.5; for(int i=0;i<5;i++){ s+=a*vnoise(p); p=p*2.03+vec2(17.1,9.2); a*=.5; } return s; }\n"
	"float luma(vec3 c){ return dot(c, vec3(.299,.587,.114)); }\n"
	"vec3 glowAt(vec2 uv, float radiusPx, float threshold){\n"
	"  vec3 acc=vec3(0.); float wsum=0.;\n"
	"  for(int i=0;i<40;i++){\n"
	"    float fi=float(i)+.5; float r=sqrt(fi/40.)*radiusPx; float a=fi*2.39996;\n"
	"    vec2 o=vec2(cos(a),sin(a))*r/resolution;\n"
	"    vec3 s=TEX(uv+o).rgb;\n"
	"    float w=exp(-r*r/(radiusPx*radiusPx*.35));\n"
	"    acc+=max(s-threshold,0.)*w; wsum+=w;\n"
	"  }\n"
	"  return acc/wsum;\n"
	"}\n"
	"#line 1\n";

/* -------------------------------------------------------------- CustomShader */

CustomShader::CustomShader(const std::string &fragSource)
    : source(fragSource), startFrame(shState->graphics().getFrameCount()),
      timeOverride(0), hasTimeOverride(false), usable(false)
{
	programs[0] = programs[1] = 0;
	TEXFBO::init(scratchTex);
	program(ViewportKind); /* throws on error */
	usable = true;
}

CustomShader::~CustomShader()
{
	delete programs[0];
	delete programs[1];
	TEXFBO::fini(scratchTex);
}

CustomProgram &CustomShader::program(Kind kind)
{
	if (programs[kind])
		return *programs[kind];

	CustomProgram *p = new CustomProgram;
	std::string err;
	std::string vert = prelude(false) + (kind == SpriteKind ? vertSprite : vertViewport);
	std::string frag = prelude(true) + fragHeader + source;

	if (!p->build(vert, frag, err))
	{
		delete p;
		throw Exception(Exception::MKXPError, "Shader: %s", err.c_str());
	}
	programs[kind] = p;
	return *p;
}

float CustomShader::getTime() const
{
	if (hasTimeOverride)
		return timeOverride;
	int fr = shState->graphics().getFrameRate();
	return (float)(shState->graphics().getFrameCount() - startFrame) / (float)(fr > 0 ? fr : 60);
}

void CustomShader::setFloats(const std::string &name, const std::vector<float> &v)
{
	Value &val = values[name];
	val.floats = v;
	val.bitmap = 0;
}

void CustomShader::setTexture(const std::string &name, Bitmap *bitmap)
{
	Value &val = values[name];
	val.floats.clear();
	val.bitmap = bitmap;
}

void CustomShader::clearTexture(const std::string &name)
{
	values.erase(name);
}

TEXFBO &CustomShader::scratch(int w, int h)
{
	if (scratchTex.width != w || scratchTex.height != h)
	{
		TEXFBO::fini(scratchTex);
		TEXFBO::init(scratchTex);
		TEXFBO::allocEmpty(scratchTex, w, h);
		TEXFBO::linkFBO(scratchTex);
	}
	return scratchTex;
}

static int compsOf(GLenum type)
{
	switch (type)
	{
	case GL_FLOAT: case GL_INT: case GL_BOOL: return 1;
	case GL_FLOAT_VEC2: case GL_INT_VEC2: case GL_BOOL_VEC2: return 2;
	case GL_FLOAT_VEC3: case GL_INT_VEC3: case GL_BOOL_VEC3: return 3;
	case GL_FLOAT_VEC4: case GL_INT_VEC4: case GL_BOOL_VEC4: return 4;
	case GL_FLOAT_MAT2: return 4;
	case GL_FLOAT_MAT3: return 9;
	case GL_FLOAT_MAT4: return 16;
	default: return 0;
	}
}

void CustomShader::applyCommon(CustomProgram &prog, const Vec2 &resolution, float opacity, const Vec4 &srcRect)
{
	if (prog.u_tex >= 0)        gl.Uniform1i(prog.u_tex, 0);
	if (prog.u_time >= 0)       gl.Uniform1f(prog.u_time, getTime());
	if (prog.u_resolution >= 0) gl.Uniform2f(prog.u_resolution, resolution.x, resolution.y);
	if (prog.u_opacity >= 0)    gl.Uniform1f(prog.u_opacity, opacity);
	if (prog.u_srcRect >= 0)    gl.Uniform4f(prog.u_srcRect, srcRect.x, srcRect.y, srcRect.z, srcRect.w);

	unsigned unit = 1;
	for (std::map<std::string, Value>::iterator it = values.begin(); it != values.end(); ++it)
	{
		std::map<std::string, CustomProgram::Uniform>::iterator u = prog.uniforms.find(it->first);
		if (u == prog.uniforms.end() || u->second.loc < 0)
			continue;
		const CustomProgram::Uniform &un = u->second;
		const Value &v = it->second;

		if (un.type == GL_SAMPLER_2D)
		{
			if (v.bitmap && !v.bitmap->isDisposed() && unit < 8)
				prog.bindUserTexture(un.loc, unit++, v.bitmap->getGLTypes().tex);
			continue;
		}

		int comps = compsOf(un.type);
		if (comps == 0 || v.floats.empty())
			continue;
		GLsizei count = (GLsizei)(v.floats.size() / comps);
		if (count > un.size) count = un.size;
		if (count < 1)
			continue;

		const float *f = &v.floats[0];
		switch (un.type)
		{
		case GL_INT: case GL_BOOL: case GL_INT_VEC2: case GL_BOOL_VEC2:
		case GL_INT_VEC3: case GL_BOOL_VEC3: case GL_INT_VEC4: case GL_BOOL_VEC4:
		{
			std::vector<GLint> iv(count * comps);
			for (size_t k = 0; k < iv.size(); ++k) iv[k] = (GLint)f[k];
			if (comps == 1) gl.Uniform1iv(un.loc, count, &iv[0]);
			else if (comps == 2) gl.Uniform2iv(un.loc, count, &iv[0]);
			else if (comps == 3) gl.Uniform3iv(un.loc, count, &iv[0]);
			else gl.Uniform4iv(un.loc, count, &iv[0]);
			break;
		}
		case GL_FLOAT:      gl.Uniform1fv(un.loc, count, f); break;
		case GL_FLOAT_VEC2: gl.Uniform2fv(un.loc, count, f); break;
		case GL_FLOAT_VEC3: gl.Uniform3fv(un.loc, count, f); break;
		case GL_FLOAT_VEC4: gl.Uniform4fv(un.loc, count, f); break;
		case GL_FLOAT_MAT4: gl.UniformMatrix4fv(un.loc, count, GL_FALSE, f); break;
		default: break;
		}
	}
	gl.ActiveTexture(GL_TEXTURE0);
}

void CustomShader::drawViewport(TEXFBO &content, const IntRect &rect)
{
	CustomProgram &prog = program(ViewportKind);
	prog.bind();
	prog.applyViewportProj();
	prog.setTranslation(Vec2i());
	prog.setTexSize(Vec2i(content.width, content.height));
	applyCommon(prog, Vec2(rect.w, rect.h), 1.0f, Vec4(0, 0, 1, 1));

	TEX::bind(content.tex);
	TEX::setSmooth(false);

	quad.setTexPosRect(FloatRect(0, 0, rect.w, rect.h), FloatRect(rect.x, rect.y, rect.w, rect.h));

	glState.blend.pushSet(false);
	quad.draw();
	glState.blend.pop();
}

CustomProgram &CustomShader::bindSprite(const float spriteMat[16], float opacity,
                                        const Vec2i &bitmapSize, const FloatRect &src)
{
	CustomProgram &prog = program(SpriteKind);
	prog.bind();
	prog.applyViewportProj();
	prog.setSpriteMat(spriteMat);

	float bw = bitmapSize.x > 0 ? (float)bitmapSize.x : 1.f;
	float bh = bitmapSize.y > 0 ? (float)bitmapSize.y : 1.f;
	Vec4 sr(src.x / bw, src.y / bh, (src.w > 0 ? src.w : 1.f) / bw, (src.h > 0 ? src.h : 1.f) / bh);
	applyCommon(prog, Vec2(src.w > 0 ? src.w : 1.f, src.h > 0 ? src.h : 1.f), opacity, sr);
	return prog;
}
