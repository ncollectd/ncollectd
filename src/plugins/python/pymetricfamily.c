// SPDX-License-Identifier: GPL-2.0-only OR MIT
// SPDX-FileCopyrightText: Copyright (C) 2009  Sven Trenkel
// SPDX-FileContributor: Sven Trenkel <collectd at semidefinite.de>

#include <Python.h>
#include <structmember.h>

#include "plugin.h"
#include "libutils/common.h"
#include "libutils/itoa.h"
#include "libutils/dtoa.h"

#include "cpython.h"

#pragma GCC diagnostic ignored "-Wcast-function-type"

static char fam_name_doc[] = "The name of the metric family.";

static char fam_help_doc[] = "Brief description of the metric family.";

static char fam_unit_doc[] = "Specifies the metric family units.";

static char fam_type_doc[] = "The metric family type.";

static char fam_metrics_doc[] = "List of metrics.";

static char MetricFamily_doc[] =
    "The MetricFamily class is a wrapper around the ncollectd metric_family_t.\n"
    "It can be used to submit metrics.\n"
    "Metric families can be dispatched at any time and can be received with "
    "register_write.";

static char fam_dispatch_doc[] =
    "dispatch([time]) -> None.  Dispatch metrics.\n"
    "\n"
    "Dispatch this metrics to the ncollectd process.\n"
    "\n"
    "If you do not submit the metrics the value saved in its member will be submitted.\n"
    "If you do provide the metrics it will be used instead, "
    "without altering the metrics in the metrics family.";

static char fam_append_doc[] =
    "append([metrics]) -> None.  Append metrics.\n"
    "\n"
    "Append this metrics to this metrics family.\n";

static int MetricFamily_init(PyObject *s, PyObject *args, PyObject *kwds)
{
    MetricFamily *self = (MetricFamily *)s;
    PyObject *name = NULL;
    int type = METRIC_TYPE_UNKNOWN;
    PyObject *help = NULL;
    PyObject *unit = NULL;
    PyObject *metrics= NULL;

    static char *kwlist[] = {"name", "type", "help", "unit", "metrics", NULL};

    int status = PyArg_ParseTupleAndKeywords(args, kwds, "Oi|OOO", kwlist,
                                             &name, &type, &help, &unit, &metrics);
    if (status == 0)
        return -1;

    if (!IS_BYTES_OR_UNICODE(name)) {
        PyErr_SetString(PyExc_TypeError, "argument 1 must be a str");
        return -1;
    }

    if ((help != NULL) && (help != Py_None) && !IS_BYTES_OR_UNICODE(help)) {
        PyErr_SetString(PyExc_TypeError, "help must be a str");
        return -1;
    }

    if ((unit != NULL) && (unit != Py_None) && !IS_BYTES_OR_UNICODE(unit)) {
        PyErr_SetString(PyExc_TypeError, "unit must be a str");
        return -1;
    }

    if ((metrics != NULL) && (metrics != Py_None) &&
        (!PyTuple_Check(metrics) && !PyList_Check(metrics))) {
        PyErr_SetString(PyExc_TypeError, "metrics must be a list or a tuple");
        return -1;
    }

    switch (type) {
    case METRIC_TYPE_UNKNOWN:
    case METRIC_TYPE_GAUGE:
    case METRIC_TYPE_COUNTER:
    case METRIC_TYPE_STATE_SET:
    case METRIC_TYPE_INFO:
    case METRIC_TYPE_SUMMARY:
    case METRIC_TYPE_HISTOGRAM:
    case METRIC_TYPE_GAUGE_HISTOGRAM:
        break;
    default:
        PyErr_Format(PyExc_TypeError, "invalid metric type: %d", type);
        return -1;
        break;
    }
    self->type = type;

    PyObject *old_name = self->name;
    Py_INCREF(name);
    self->name = name;
    Py_XDECREF(old_name);

    if (help == Py_None)
        help = NULL;
    if (help != NULL) {
        PyObject *old_help = self->help;
        Py_INCREF(help);
        self->help = help;
        Py_XDECREF(old_help);
    } else {
        Py_CLEAR(self->help);
    }

    if (unit == Py_None)
        unit = NULL;
    if (unit != NULL) {
        PyObject *old_unit = self->unit;
        Py_INCREF(unit);
        self->unit = unit;
        Py_XDECREF(old_unit);
    } else {
        Py_CLEAR(self->unit);
    }

    if ((metrics == NULL) || (metrics == Py_None)) {
        metrics = PyList_New(0); /* New reference. */
        if (metrics == NULL)
            return -1;
        PyObject *old_metrics = self->metrics;
        self->metrics = metrics;
        Py_XDECREF(old_metrics);
    } else {
        PyObject *old_metrics = self->metrics;
        Py_INCREF(metrics);
        self->metrics = metrics;
        Py_XDECREF(old_metrics);
    }

    return 0;
}

static int build_metric(metric_t *m, int metric_type, PyObject *item)
{
    Metric *cpy_metric = NULL;

    switch (metric_type) {
    case METRIC_TYPE_UNKNOWN:
        if (PyObject_TypeCheck(item, &MetricUnknownDoubleType)) {
            MetricUnknownDouble *unknown = (MetricUnknownDouble *) item;
            m->value = VALUE_UNKNOWN_FLOAT64(unknown->value);
            cpy_metric = &unknown->metric;
        } else if (PyObject_TypeCheck(item, &MetricUnknownLongType)) {
            MetricUnknownLong *unknown = (MetricUnknownLong*) item;
            m->value = VALUE_UNKNOWN_INT64(unknown->value);
            cpy_metric = &unknown->metric;
        }
        break;
    case METRIC_TYPE_GAUGE:
        if (PyObject_TypeCheck(item, &MetricGaugeDoubleType)) {
            MetricGaugeDouble *gauge = (MetricGaugeDouble *) item;
            m->value = VALUE_GAUGE_FLOAT64(gauge->value);
            cpy_metric = &gauge->metric;
        } else if (PyObject_TypeCheck(item, &MetricGaugeLongType)) {
            MetricGaugeLong *gauge = (MetricGaugeLong *) item;
            m->value = VALUE_GAUGE_INT64(gauge->value);
            cpy_metric = &gauge->metric;
        }
        break;
    case METRIC_TYPE_COUNTER:
        if (PyObject_TypeCheck(item, &MetricCounterULongType)) {
            MetricCounterULong *counter = (MetricCounterULong *) item;
            m->value = VALUE_COUNTER_UINT64(counter->value);
            cpy_metric = &counter->metric;
        } else if (PyObject_TypeCheck(item, &MetricCounterDoubleType)) {
            MetricCounterDouble *counter = (MetricCounterDouble *) item;
            m->value = VALUE_COUNTER_FLOAT64(counter->value);
            cpy_metric = &counter->metric;
        }
        break;
    case METRIC_TYPE_STATE_SET:
        if (PyObject_TypeCheck(item, &MetricStateSetType)) {
            MetricStateSet *set = (MetricStateSet *) item;
            cpy_metric = &set->metric;
            if (cpy_build_state_set(set->set, &m->value.state_set) != 0)
                return -1;
        }
        break;
    case METRIC_TYPE_INFO:
        if (PyObject_TypeCheck(item, &MetricInfoType)) {
            MetricInfo *info = (MetricInfo *) item;
            cpy_metric = &info->metric;
            if (cpy_build_labels(info->info, &m->value.info) != 0)
                return -1;
        }
        break;
    case METRIC_TYPE_SUMMARY:
        if (PyObject_TypeCheck(item, &MetricSummaryType)) {
            MetricSummary *summary = (MetricSummary *) item;
            cpy_metric = &summary->metric;
            m->value.summary = cpy_build_summary (summary->quantiles);
            if (m->value.summary == NULL) {
                cpy_metric = NULL;
            } else {
                m->value.summary->sum = summary->sum;
                m->value.summary->count = summary->count;
            }
        }
        break;
    case METRIC_TYPE_HISTOGRAM:
        if (PyObject_TypeCheck(item, &MetricHistogramType)) {
            MetricHistogram *histogram = (MetricHistogram *) item;
            cpy_metric = &histogram->metric;
            m->value.histogram = cpy_build_histogram(histogram->buckets);
            if (m->value.histogram == NULL) {
                cpy_metric = NULL;
            } else {
                m->value.histogram->sum = histogram->sum;
            }
        }
        break;
    case METRIC_TYPE_GAUGE_HISTOGRAM:
        if (PyObject_TypeCheck(item, &MetricGaugeHistogramType)) {
            MetricGaugeHistogram *gauge_histogram = (MetricGaugeHistogram *) item;
            cpy_metric = &gauge_histogram->metric;
            m->value.histogram = cpy_build_histogram(gauge_histogram->buckets);
            if (m->value.histogram == NULL) {
                cpy_metric = NULL;
            } else {
                m->value.histogram->sum = gauge_histogram->sum;
            }
        }
        break;
    }

    if (cpy_metric == NULL) {
        if (!PyErr_Occurred())
            PyErr_SetString(PyExc_TypeError, "metric type does not match the family");
        return -1;
    }

    m->time = DOUBLE_TO_CDTIME_T(cpy_metric->time);
    m->interval = DOUBLE_TO_CDTIME_T(cpy_metric->interval);

    if (cpy_build_labels(cpy_metric->labels, &m->label) != 0)
        return -1;

    return 0;
}

static PyObject *MetricFamily_dispatch(PyObject *s, PyObject *args, PyObject *kwds)
{
    int ret;
    MetricFamily *self = (MetricFamily *) s;
    double time = 0;
    static char *kwlist[] = {"time" , NULL};

    int status = PyArg_ParseTupleAndKeywords(args, kwds, "|d", kwlist, &time);
    if (status == 0)
        return NULL;

    if (self->name == NULL) {
        PyErr_SetString(PyExc_TypeError, "missing name");
        return NULL;
    }

    if (!IS_BYTES_OR_UNICODE(self->name)) {
        PyErr_SetString(PyExc_TypeError, "name must be str");
        return NULL;
    }

    if ((self->help != NULL) && (self->help != Py_None) && !IS_BYTES_OR_UNICODE(self->help)) {
        PyErr_SetString(PyExc_TypeError, "help must be str");
        return NULL;
    }

    if ((self->unit != NULL) && (self->unit != Py_None) && !IS_BYTES_OR_UNICODE(self->unit)) {
        PyErr_SetString(PyExc_TypeError, "unit must be str");
        return NULL;
    }

    if (time < 0) {
        PyErr_SetString(PyExc_TypeError, "time must be greater than zero");
        return NULL;
    }

    switch (self->type) {
    case METRIC_TYPE_UNKNOWN:
    case METRIC_TYPE_GAUGE:
    case METRIC_TYPE_COUNTER:
    case METRIC_TYPE_STATE_SET:
    case METRIC_TYPE_INFO:
    case METRIC_TYPE_SUMMARY:
    case METRIC_TYPE_HISTOGRAM:
    case METRIC_TYPE_GAUGE_HISTOGRAM:
        break;
    default:
        PyErr_SetString(PyExc_TypeError, "invalid metric type value");
        return NULL;
        break;
    }

    metric_family_t fam = {0};

    fam.type = self->type;

    if (self->metrics == NULL)
        Py_RETURN_NONE;

    PyObject *name = self->name;
    PyObject *help = (self->help == Py_None) ? NULL : self->help;
    PyObject *unit = (self->unit == Py_None) ? NULL : self->unit;
    Py_INCREF(name);
    Py_XINCREF(help);
    Py_XINCREF(unit);

    if (unit != NULL) {
        fam.unit = discard_const(cpy_unicode_or_bytes_to_string(&unit));
        if (fam.unit == NULL)
            goto error;
    }
    if (help != NULL) {
        fam.help = discard_const(cpy_unicode_or_bytes_to_string(&help));
        if (fam.help == NULL)
            goto error;
    }
    fam.name = discard_const(cpy_unicode_or_bytes_to_string(&name));
    if (fam.name == NULL)
        goto error;

    PyObject *metrics_list = self->metrics;
    Py_INCREF(metrics_list);

    PyObject *seq_metrics = PySequence_Tuple(metrics_list);
    Py_DECREF(metrics_list);
    if (seq_metrics == NULL)
        goto error;

    Py_ssize_t size = PySequence_Fast_GET_SIZE(seq_metrics);
    if (size < 0)
        goto error;

    if (size == 0) {
        Py_XDECREF(name);
        Py_XDECREF(help);
        Py_XDECREF(unit);
        Py_DECREF(seq_metrics);
        Py_RETURN_NONE;
    }

    fam.metric.ptr = calloc(size, sizeof(*fam.metric.ptr));
    if (fam.metric.ptr == NULL) {
        PyErr_NoMemory();
        Py_DECREF(seq_metrics);
        goto error;
    }

    PyObject **items = PySequence_Fast_ITEMS(seq_metrics);

    fam.metric.num = size;

    for (Py_ssize_t i = 0; i < size; ++i) {
        PyObject *item = items[i]; /* Borrowed reference. */
        if (item == NULL) {
            Py_DECREF(seq_metrics);
            metric_list_reset(&fam.metric, fam.type);
            goto error;
        }

        metric_t *m = fam.metric.ptr + i;

        status = build_metric(m, fam.type, item);
        if (status != 0) {
            Py_DECREF(seq_metrics);
            metric_list_reset(&fam.metric, fam.type);
            goto error;
        }

        if (PyErr_Occurred() != NULL) {
            Py_DECREF(seq_metrics);
            metric_list_reset(&fam.metric, fam.type);
            goto error;
        }
    }

    Py_DECREF(seq_metrics);

    Py_BEGIN_ALLOW_THREADS;
    ret = plugin_dispatch_metric_family(&fam, DOUBLE_TO_CDTIME_T(time));
    Py_END_ALLOW_THREADS;

    PyObject *empty = PyList_New(0);
    if (empty == NULL)
        goto error;
    PyObject *old_metrics = self->metrics;
    self->metrics = empty;
    Py_XDECREF(old_metrics);

    Py_XDECREF(name);
    Py_XDECREF(help);
    Py_XDECREF(unit);

    if (ret != 0) {
        PyErr_SetString(PyExc_RuntimeError, "error dispatching metric family, read the logs");
        return NULL;
    }

    Py_RETURN_NONE;

error:
    Py_XDECREF(name);
    Py_XDECREF(help);
    Py_XDECREF(unit);

    return NULL;
}

static bool check_metric_type(metric_type_t metric_type, PyObject *item)
{
    switch (metric_type) {
    case METRIC_TYPE_UNKNOWN:
        if (PyObject_TypeCheck(item, &MetricUnknownDoubleType))
            return true;
        if (PyObject_TypeCheck(item, &MetricUnknownLongType))
            return true;
        break;
    case METRIC_TYPE_GAUGE:
        if (PyObject_TypeCheck(item, &MetricGaugeDoubleType))
            return true;
        if (PyObject_TypeCheck(item, &MetricGaugeLongType))
            return true;
        break;
    case METRIC_TYPE_COUNTER:
        if (PyObject_TypeCheck(item, &MetricCounterULongType))
            return true;
        if (PyObject_TypeCheck(item, &MetricCounterDoubleType))
            return true;
        break;
    case METRIC_TYPE_STATE_SET:
        if (PyObject_TypeCheck(item, &MetricStateSetType))
            return true;
        break;
    case METRIC_TYPE_INFO:
        if (PyObject_TypeCheck(item, &MetricInfoType))
            return true;
        break;
    case METRIC_TYPE_SUMMARY:
        if (PyObject_TypeCheck(item, &MetricSummaryType))
            return true;
        break;
    case METRIC_TYPE_HISTOGRAM:
        if (PyObject_TypeCheck(item, &MetricHistogramType))
            return true;
        break;
    case METRIC_TYPE_GAUGE_HISTOGRAM:
        if (PyObject_TypeCheck(item, &MetricGaugeHistogramType))
            return true;
        break;
    }
    return false;
}

static PyObject *MetricFamily_append(PyObject *s, PyObject *args, PyObject *kwds)
{
    MetricFamily *self = (MetricFamily *) s;
    PyObject *metrics = NULL;
    static char *kwlist[] = {"metrics", NULL};

    int status = PyArg_ParseTupleAndKeywords(args, kwds, "|O", kwlist, &metrics);
    if (status == 0)
        return NULL;

    if (metrics == NULL)
        Py_RETURN_NONE;

    if (self->metrics == NULL) {
        self->metrics = PyList_New(0); /* New reference. */
        if (self->metrics == NULL)
            return NULL;
    } else if (!PyList_Check(self->metrics)) {
        /* The constructor also accepts a tuple, but PyList_Append() needs a list. */
        PyObject *list = PySequence_List(self->metrics); /* New reference. */
        if (list == NULL)
            return NULL;
        PyObject *old_metrics = self->metrics;
        self->metrics = list;
        Py_DECREF(old_metrics);
    }

    if ((!PyTuple_Check(metrics) && !PyList_Check(metrics))) {
        if (check_metric_type(self->type, metrics) == false) {
            PyErr_SetString(PyExc_RuntimeError, "metric type mismatch");
            return NULL;
        }

        if (PyList_Append(self->metrics, metrics) != 0)
            return NULL;

        Py_RETURN_NONE;
    }

    PyObject *seq_metrics = PySequence_Tuple(metrics);
    if (seq_metrics == NULL)
         return NULL;

    Py_ssize_t size = PySequence_Fast_GET_SIZE(seq_metrics);
    if (size < 0) {
        Py_DECREF(seq_metrics);
        return NULL;
    }

    PyObject **items = PySequence_Fast_ITEMS(seq_metrics);
    for (Py_ssize_t i = 0; i < size; ++i) {
        PyObject *item = items[i]; /* Borrowed reference. */
        if (item == NULL) {
            Py_DECREF(seq_metrics);
            return NULL;
        }

        if (check_metric_type(self->type, item) == false)  {
            PyErr_SetString(PyExc_RuntimeError, "metric type mismatch");
            Py_DECREF(seq_metrics);
            return NULL;
        }

        if (PyList_Append(self->metrics, item) != 0) {
            Py_DECREF(seq_metrics);
            return NULL;
        }
    }

    Py_DECREF(seq_metrics);


    Py_RETURN_NONE;
}

static PyObject *MetricFamily_new(PyTypeObject *type, __attribute__((unused)) PyObject *args,
                                  __attribute__((unused)) PyObject *kwds)
{
    MetricFamily *self = (MetricFamily *)type->tp_alloc(type, 0);
    if (self == NULL)
        return NULL;

    self->name = NULL;
    self->help = NULL;
    self->unit = NULL;
    self->type = METRIC_TYPE_UNKNOWN;
    self->metrics = PyList_New(0);
    if (self->metrics == NULL) {
        Py_DECREF(self);
        return NULL;
    }

    return (PyObject *)self;
}

const char *cpy_metric_type(metric_type_t type)
{
    switch(type) {
    case METRIC_TYPE_UNKNOWN:
        return "METRIC_TYPE_UNKNOWN";
    case METRIC_TYPE_GAUGE:
        return "METRIC_TYPE_GAUGE";
    case METRIC_TYPE_COUNTER:
        return "METRIC_TYPE_COUNTER";
    case METRIC_TYPE_STATE_SET:
        return "METRIC_TYPE_STATE_SET";
    case METRIC_TYPE_INFO:
        return "METRIC_TYPE_INFO";
    case METRIC_TYPE_SUMMARY:
        return "METRIC_TYPE_SUMMARY";
    case METRIC_TYPE_HISTOGRAM:
        return "METRIC_TYPE_HISTOGRAM";
    case METRIC_TYPE_GAUGE_HISTOGRAM:
        return "METRIC_TYPE_GAUGE_HISTOGRAM";
    }
    return NULL;
}

static PyObject *MetricFamily_repr(PyObject *s)
{
    static PyObject *l_open, *l_type, *l_name, *l_help, *l_unit, *l_metrics, *l_closing;
    MetricFamily *self = (MetricFamily *)s;

    if (l_open == NULL)
        l_open = cpy_string_to_unicode_or_bytes("(");
    if (l_type == NULL)
        l_type = cpy_string_to_unicode_or_bytes("type=");
    if (l_name == NULL)
        l_name = cpy_string_to_unicode_or_bytes(",name=");
    if (l_help == NULL)
        l_help = cpy_string_to_unicode_or_bytes(",help=");
    if (l_unit== NULL)
        l_unit = cpy_string_to_unicode_or_bytes(",unit=");
    if (l_metrics == NULL)
        l_metrics = cpy_string_to_unicode_or_bytes(",metrics=");
    if (l_closing == NULL)
        l_closing = cpy_string_to_unicode_or_bytes(")");

    if ((l_open == NULL) || (l_type == NULL) || (l_name == NULL) || (l_help == NULL) ||
        (l_unit == NULL) || (l_metrics == NULL) || (l_closing == NULL))
        return NULL;

    PyObject *ret = cpy_string_to_unicode_or_bytes(s->ob_type->tp_name);
    if (ret == NULL)
        return NULL;

    CPY_STRCAT(&ret, l_open);

    CPY_STRCAT(&ret, l_type);
    const char *metric_type = cpy_metric_type(self->type);
    if (metric_type != NULL) {
        PyObject *type = cpy_string_to_unicode_or_bytes(metric_type);
        if (type == NULL) {
            Py_XDECREF(ret);
            return NULL;
        }
        CPY_STRCAT_AND_DEL(&ret, type);
    } else {
        PyObject *tmp = PyInt_FromLong(self->type);
        if (tmp == NULL) {
            Py_XDECREF(ret);
            return NULL;
        }
        CPY_SUBSTITUTE(PyObject_Repr, tmp, tmp);
        CPY_STRCAT_AND_DEL(&ret, tmp);
    }

    if (self->name != 0) {
        CPY_STRCAT(&ret, l_name);
        PyObject *tmp = PyObject_Repr(self->name);
        if (tmp == NULL) {
            Py_XDECREF(ret);
            return NULL;
        }
        CPY_STRCAT_AND_DEL(&ret, tmp);
    }

    if (self->help != 0) {
        CPY_STRCAT(&ret, l_help);
        PyObject *tmp = PyObject_Repr(self->help);
        if (tmp == NULL) {
            Py_XDECREF(ret);
            return NULL;
        }
        CPY_STRCAT_AND_DEL(&ret, tmp);
    }

    if (self->unit != 0) {
        CPY_STRCAT(&ret, l_unit);
        PyObject *tmp = PyObject_Repr(self->unit);
        if (tmp == NULL) {
            Py_XDECREF(ret);
            return NULL;
        }
        CPY_STRCAT_AND_DEL(&ret, tmp);
    }

    if ((self->metrics != NULL) &&
        (!PyList_Check(self->metrics) || PySequence_Length(self->metrics) > 0)) {
        CPY_STRCAT(&ret, l_metrics);
        PyObject *tmp = PyObject_Repr(self->metrics);
        if (tmp == NULL) {
            Py_XDECREF(ret);
            return NULL;
        }
        CPY_STRCAT_AND_DEL(&ret, tmp);
    }

    CPY_STRCAT(&ret, l_closing);

    return ret;
}

static int MetricFamily_traverse(PyObject *self, visitproc visit, void *arg)
{
    MetricFamily *n = (MetricFamily *)self;
    Py_VISIT(n->name);
    Py_VISIT(n->help);
    Py_VISIT(n->unit);
    Py_VISIT(n->metrics);
    return 0;
}

static int MetricFamily_clear(PyObject *self)
{
    MetricFamily *n = (MetricFamily *)self;
    Py_CLEAR(n->name);
    Py_CLEAR(n->help);
    Py_CLEAR(n->unit);
    Py_CLEAR(n->metrics);
    return 0;
}

static void MetricFamily_dealloc(PyObject *self)
{
    PyObject_GC_UnTrack(self);
    MetricFamily_clear(self);
    self->ob_type->tp_free(self);
}

static PyMethodDef MetricFamily_methods[] = {
    {"dispatch", (PyCFunction)MetricFamily_dispatch, METH_VARARGS | METH_KEYWORDS, fam_dispatch_doc},
    {"append", (PyCFunction)MetricFamily_append, METH_VARARGS | METH_KEYWORDS, fam_append_doc},
    {NULL}
};

static PyMemberDef MetricFamily_members[] = {
    {"name",        T_OBJECT,    offsetof(MetricFamily, name),    0,        fam_name_doc   },
    {"help",        T_OBJECT,    offsetof(MetricFamily, help),    0,        fam_help_doc   },
    {"unit",        T_OBJECT,    offsetof(MetricFamily, unit),    0,        fam_unit_doc   },
    {"type",        T_INT,       offsetof(MetricFamily, type),    READONLY, fam_type_doc   },
    {"metrics",     T_OBJECT_EX, offsetof(MetricFamily, metrics), 0,        fam_metrics_doc},
    {NULL}
};

PyTypeObject MetricFamilyType = {
    CPY_INIT_TYPE "ncollectd.MetricFamily", /* tp_name */
    sizeof(MetricFamily),                   /* tp_basicsize */
    0,                                      /* Will be filled in later */
    MetricFamily_dealloc,                   /* tp_dealloc */
    0,                                      /* tp_print */
    0,                                      /* tp_getattr */
    0,                                      /* tp_setattr */
    0,                                      /* tp_compare */
    MetricFamily_repr,                      /* tp_repr */
    0,                                      /* tp_as_number */
    0,                                      /* tp_as_sequence */
    0,                                      /* tp_as_mapping */
    0,                                      /* tp_hash */
    0,                                      /* tp_call */
    0,                                      /* tp_str */
    0,                                      /* tp_getattro */
    0,                                      /* tp_setattro */
    0,                                      /* tp_as_buffer */
    Py_TPFLAGS_DEFAULT | Py_TPFLAGS_BASETYPE | Py_TPFLAGS_HAVE_GC, /*tp_flags*/
    MetricFamily_doc,                       /* tp_doc */
    MetricFamily_traverse,                  /* tp_traverse */
    MetricFamily_clear,                     /* tp_clear */
    0,                                      /* tp_richcompare */
    0,                                      /* tp_weaklistoffset */
    0,                                      /* tp_iter */
    0,                                      /* tp_iternext */
    MetricFamily_methods,                   /* tp_methods */
    MetricFamily_members,                   /* tp_members */
    0,                                      /* tp_getset */
    0,                                      /* tp_base */
    0,                                      /* tp_dict */
    0,                                      /* tp_descr_get */
    0,                                      /* tp_descr_set */
    0,                                      /* tp_dictoffset */
    MetricFamily_init,                      /* tp_init */
    0,                                      /* tp_alloc */
    MetricFamily_new                        /* tp_new */
};
