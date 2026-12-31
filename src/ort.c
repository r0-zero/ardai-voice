#include "ort.h"

#include <onnxruntime_c_api.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the oldest API version whose functions are used here; a newer runtime serves it too */
#define ORT_MIN_API 16

#define MAX_IO 16

struct ort_model {
	OrtSession *sess;
	int nin, nout;
	char *in_names[MAX_IO], *out_names[MAX_IO];
	int64_t in_dims[MAX_IO][8];
	int in_rank[MAX_IO];
	int in_int64[MAX_IO];
};

static const OrtApi *api;
static OrtEnv *env;
static OrtAllocator *alloc;
static OrtMemoryInfo *meminfo;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static char init_err[200];

static void
init(void)
{
	const OrtApiBase *b = OrtGetApiBase();
	int v;

	for (v = ORT_API_VERSION; v >= ORT_MIN_API && !api; v--)
		api = b->GetApi(v);
	if (!api) {
		snprintf(init_err, sizeof init_err, "ONNX Runtime %s is too old", b->GetVersionString());
		return;
	}
	if (api->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "ardai-voice", &env) ||
	    api->GetAllocatorWithDefaultOptions(&alloc) ||
	    api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &meminfo)) {
		snprintf(init_err, sizeof init_err, "ONNX Runtime could not start");
		api = NULL;
	}
}

/* takes the status: 0 when there was none, else -1 with its message in err */
static int
check(OrtStatus *st, char *err, size_t errlen)
{
	if (!st)
		return 0;
	if (err && errlen)
		snprintf(err, errlen, "%s", api->GetErrorMessage(st));
	api->ReleaseStatus(st);
	return -1;
}

static int
read_io(struct ort_model *m, char *err, size_t errlen)
{
	size_t n, i, k;
	char *name;
	OrtTypeInfo *ti;
	const OrtTensorTypeAndShapeInfo *tsi;
	ONNXTensorElementDataType et;

	if (check(api->SessionGetInputCount(m->sess, &n), err, errlen))
		return -1;
	if (n > MAX_IO)
		n = MAX_IO;
	m->nin = (int)n;
	for (i = 0; i < n; i++) {
		if (check(api->SessionGetInputName(m->sess, i, alloc, &name), err, errlen))
			return -1;
		m->in_names[i] = strdup(name);
		check(api->AllocatorFree(alloc, name), NULL, 0);
		if (check(api->SessionGetInputTypeInfo(m->sess, i, &ti), err, errlen))
			return -1;
		if (!check(api->CastTypeInfoToTensorInfo(ti, &tsi), NULL, 0) && tsi) {
			size_t rank = 0;

			check(api->GetDimensionsCount(tsi, &rank), NULL, 0);
			if (rank > 8)
				rank = 8;
			m->in_rank[i] = (int)rank;
			check(api->GetDimensions(tsi, m->in_dims[i], rank), NULL, 0);
			for (k = 0; k < rank; k++)
				if (m->in_dims[i][k] <= 0)
					m->in_dims[i][k] = -1;
			et = ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT;
			check(api->GetTensorElementType(tsi, &et), NULL, 0);
			m->in_int64[i] = et == ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64;
		}
		api->ReleaseTypeInfo(ti);
	}
	if (check(api->SessionGetOutputCount(m->sess, &n), err, errlen))
		return -1;
	if (n > MAX_IO)
		n = MAX_IO;
	m->nout = (int)n;
	for (i = 0; i < n; i++) {
		if (check(api->SessionGetOutputName(m->sess, i, alloc, &name), err, errlen))
			return -1;
		m->out_names[i] = strdup(name);
		check(api->AllocatorFree(alloc, name), NULL, 0);
	}
	return 0;
}

struct ort_model *
ort_load(const char *path, const char *provider, int threads, char *err, size_t errlen)
{
	struct ort_model *m;
	OrtSessionOptions *so = NULL;

	pthread_once(&once, init);
	if (!api) {
		snprintf(err, errlen, "%s", init_err);
		return NULL;
	}
	m = calloc(1, sizeof *m);
	if (!m || check(api->CreateSessionOptions(&so), err, errlen))
		goto fail;
	check(api->SetIntraOpNumThreads(so, threads > 0 ? threads : 1), NULL, 0);
	check(api->SetInterOpNumThreads(so, 1), NULL, 0);
	check(api->SetSessionGraphOptimizationLevel(so, ORT_ENABLE_ALL), NULL, 0);
	if (provider && !strcmp(provider, "cuda")) {
		OrtCUDAProviderOptions co;

		memset(&co, 0, sizeof co);
		if (check(api->SessionOptionsAppendExecutionProvider_CUDA(so, &co), err, errlen))
			goto fail; /* asked for the GPU and cannot have it: say so, no quiet CPU */
	}
	if (check(api->CreateSession(env, path, so, &m->sess), err, errlen))
		goto fail;
	api->ReleaseSessionOptions(so);
	so = NULL;
	if (read_io(m, err, errlen) < 0)
		goto fail;
	return m;
fail:
	if (so)
		api->ReleaseSessionOptions(so);
	ort_free(m);
	return NULL;
}

void
ort_free(struct ort_model *m)
{
	int i;

	if (!m)
		return;
	for (i = 0; i < MAX_IO; i++) {
		free(m->in_names[i]);
		free(m->out_names[i]);
	}
	if (m->sess)
		api->ReleaseSession(m->sess);
	free(m);
}

int
ort_num_inputs(const struct ort_model *m)
{
	return m->nin;
}

int
ort_num_outputs(const struct ort_model *m)
{
	return m->nout;
}

const char *
ort_input_name(const struct ort_model *m, int i)
{
	return i >= 0 && i < m->nin ? m->in_names[i] : NULL;
}

const char *
ort_output_name(const struct ort_model *m, int i)
{
	return i >= 0 && i < m->nout ? m->out_names[i] : NULL;
}

int
ort_input_shape(const struct ort_model *m, int i, int64_t *dims, int max)
{
	int k;

	if (i < 0 || i >= m->nin)
		return -1;
	for (k = 0; k < m->in_rank[i] && k < max; k++)
		dims[k] = m->in_dims[i][k];
	return m->in_rank[i];
}

int
ort_input_is_int64(const struct ort_model *m, int i)
{
	return i >= 0 && i < m->nin && m->in_int64[i];
}

int
ort_run(struct ort_model *m, const struct ort_in *in, int nin, struct ort_out *out, int nout,
	char *err, size_t errlen)
{
	OrtValue *iv[MAX_IO] = {0}, *ov[MAX_IO] = {0};
	const char *in_names[MAX_IO], *out_names[MAX_IO];
	int i, k, rc = -1;

	if (nin > m->nin || nout > m->nout || nin > MAX_IO || nout > MAX_IO) {
		snprintf(err, errlen, "wrong number of inputs or outputs");
		return -1;
	}
	for (i = 0; i < nin; i++) {
		size_t count = 1, esz = m->in_int64[i] ? sizeof(int64_t) : sizeof(float);

		for (k = 0; k < in[i].rank; k++)
			count *= (size_t)in[i].shape[k];
		in_names[i] = m->in_names[i];
		if (check(api->CreateTensorWithDataAsOrtValue(
				  meminfo, (void *)in[i].data, count * esz, in[i].shape,
				  (size_t)in[i].rank,
				  m->in_int64[i] ? ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64
						 : ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT,
				  &iv[i]),
			  err, errlen))
			goto out;
	}
	for (i = 0; i < nout; i++)
		out_names[i] = m->out_names[i];
	if (check(api->Run(m->sess, NULL, in_names, (const OrtValue *const *)iv, (size_t)nin,
			   out_names, (size_t)nout, ov),
		  err, errlen))
		goto out;
	for (i = 0; i < nout; i++) {
		OrtTensorTypeAndShapeInfo *tsi;
		size_t count, rank;
		float *p;

		if (check(api->GetTensorTypeAndShape(ov[i], &tsi), err, errlen))
			goto out;
		check(api->GetTensorShapeElementCount(tsi, &count), NULL, 0);
		check(api->GetDimensionsCount(tsi, &rank), NULL, 0);
		if (rank > 8)
			rank = 8;
		out[i].rank = (int)rank;
		check(api->GetDimensions(tsi, out[i].shape, rank), NULL, 0);
		api->ReleaseTensorTypeAndShapeInfo(tsi);
		if (count > out[i].cap) {
			snprintf(err, errlen, "output %s has %zu values, room for %zu", out_names[i],
				 count, out[i].cap);
			goto out;
		}
		if (check(api->GetTensorMutableData(ov[i], (void **)&p), err, errlen))
			goto out;
		memcpy(out[i].data, p, count * sizeof(float));
		out[i].n = count;
	}
	rc = 0;
out:
	for (i = 0; i < MAX_IO; i++) {
		if (iv[i])
			api->ReleaseValue(iv[i]);
		if (ov[i])
			api->ReleaseValue(ov[i]);
	}
	return rc;
}
