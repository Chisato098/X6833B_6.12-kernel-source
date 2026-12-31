// SPDX-License-Identifier: GPL-2.0-only
/* Diskless virt only. The G57 model acknowledges jobs without producing pixels. */
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(test) do { if (!(test)) { \
	fprintf(stderr, "EGL_FAIL:%d %s\n", __LINE__, #test); exit(1); \
} } while (0)
#define FN(name) __typeof__(&name) name = dlsym(so, #name); CHECK(name)

int main(void)
{
	static const EGLint attr[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
		EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE
	};
	static const EGLint ctx[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	static const EGLint pb[] = { EGL_WIDTH, 32, EGL_HEIGHT, 32, EGL_NONE };
	static const char *source[] = {
		"attribute vec2 pos; void main(){gl_Position=vec4(pos,0.,1.);}",
		"precision mediump float; void main(){gl_FragColor=vec4(1.,1.,0.,1.);}"
	};
	static const GLfloat vertex[] = { -1, -1, 1, -1, 0, 1 };
	EGLint major, minor, num;
	EGLConfig config;
	GLint ok;

	setvbuf(stdout, NULL, _IONBF, 0);
	printf("EGL_START:%zu\n", sizeof(void *) * 8);
	void *so = dlopen("libGLES_mali.so", RTLD_NOW | RTLD_LOCAL);
	if (!so)
		fprintf(stderr, "%s\n", dlerror());
	CHECK(so);
	FN(eglGetDisplay); FN(eglInitialize); FN(eglGetConfigs); FN(eglQueryString);
	FN(eglChooseConfig); FN(eglCreateContext); FN(eglCreatePbufferSurface);
	FN(eglMakeCurrent); FN(eglSwapBuffers); FN(eglDestroySurface);
	FN(eglDestroyContext); FN(eglTerminate); FN(eglReleaseThread);
	FN(glGetString); FN(glCreateProgram); FN(glCreateShader); FN(glCompileShader);
	FN(glShaderSource); FN(glGetShaderiv); FN(glAttachShader); FN(glDeleteShader);
	FN(glBindAttribLocation); FN(glLinkProgram); FN(glGetProgramiv); FN(glUseProgram);
	FN(glVertexAttribPointer); FN(glEnableVertexAttribArray); FN(glClearColor);
	FN(glClear); FN(glDrawArrays); FN(glFinish); FN(glGetError); FN(glDeleteProgram);

	EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	CHECK(d != EGL_NO_DISPLAY && eglInitialize(d, &major, &minor));
	CHECK(eglGetConfigs(d, NULL, 0, &num) && num > 0);
	printf("EGL_INIT:%d.%d vendor=%s configs=%d\n", major, minor, eglQueryString(d, EGL_VENDOR), num);
	CHECK(eglChooseConfig(d, attr, &config, 1, &num) && num == 1);
	EGLContext c = eglCreateContext(d, config, EGL_NO_CONTEXT, ctx);
	CHECK(c != EGL_NO_CONTEXT);
	EGLSurface surface = eglCreatePbufferSurface(d, config, pb);
	CHECK(surface != EGL_NO_SURFACE && eglMakeCurrent(d, surface, surface, c));
	printf("EGL_GL:%s %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
	GLuint program = glCreateProgram();
	CHECK(program);
	for (int i = 0; i < 2; i++) {
		GLuint shader = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);

		CHECK(shader);
		glShaderSource(shader, 1, &source[i], NULL);
		glCompileShader(shader);
		glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
		CHECK(ok);
		glAttachShader(program, shader);
		glDeleteShader(shader);
	}
	glBindAttribLocation(program, 0, "pos");
	glLinkProgram(program);
	glGetProgramiv(program, GL_LINK_STATUS, &ok);
	CHECK(ok);
	glUseProgram(program);
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, vertex);
	glEnableVertexAttribArray(0);
	for (int frame = 0; frame < 2; frame++) {
		glClearColor(0, 0, frame, 1);
		glClear(GL_COLOR_BUFFER_BIT);
		glDrawArrays(GL_TRIANGLES, 0, 3);
		glFinish();
		CHECK(glGetError() == GL_NO_ERROR && eglSwapBuffers(d, surface));
	}
	glUseProgram(0);
	glDeleteProgram(program);
	CHECK(glGetError() == GL_NO_ERROR);
	CHECK(eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT));
	CHECK(eglDestroySurface(d, surface) && eglDestroyContext(d, c));
	CHECK(eglTerminate(d) && eglReleaseThread());
	puts("EGL_END:shaders=2 draws=2 swaps=2");
	return 0;
}
