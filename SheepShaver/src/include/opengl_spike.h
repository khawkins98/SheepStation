#ifndef SHEEPSTATION_OPENGL_SPIKE_H
#define SHEEPSTATION_OPENGL_SPIKE_H

#include <stdint.h>

struct OpenGLSpikeCall {
	uint32_t selector;
	uint32_t toc;
	uint32_t msr;
	uint32_t sp;
	uint32_t gpr[8];
	double fpr[13];
};

uint32_t OpenGLSpikeDispatch(const OpenGLSpikeCall &call);
void OpenGLSpikeReset();
void OpenGLSpikeInitialize();

#endif
