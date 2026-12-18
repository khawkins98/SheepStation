#ifndef SHEEPSTATION_OPENGL_SPIKE_H
#define SHEEPSTATION_OPENGL_SPIKE_H

#include <stdint.h>

struct OpenGLSpikeCall {
	uint32_t selector;
	uint32_t toc;
	uint32_t msr;
	uint32_t gpr[5];
	double fpr[4];
};

uint32_t OpenGLSpikeDispatch(const OpenGLSpikeCall &call);
void OpenGLSpikeReset();

#endif
