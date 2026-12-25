"""The three functions of meshoptimizer the packers use (tools/pack.py, pack_table.py, make_banner.py), over the library
in builder/bin. They take the place of PyPI's "meshoptimizer", which has no ready-made packages (it needs a compiler).

It is that package's 0.2.30a0 source, and it is called the same way. One thing is kept on purpose: there,
simplify_with_attributes only takes its target_error as a ctypes.c_float, and tools/pack.py goes on with simplify()
when a plain number is refused. The models were tuned with that, so a plain number is refused here too.
"""
import ctypes
import os

import numpy as np

_bin = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "bin")
_lib = ctypes.CDLL(os.path.abspath(os.path.join(_bin, *(("win64", "meshopt.dll") if os.name == "nt" else ("linux64", "libmeshopt.so")))))

_size, _uints, _floats = ctypes.c_size_t, ctypes.POINTER(ctypes.c_uint), ctypes.POINTER(ctypes.c_float)
_lib.meshopt_simplify.argtypes = [_uints, _uints, _size, _floats, _size, _size, _size, ctypes.c_float, ctypes.c_uint, _floats]
_lib.meshopt_simplifyWithAttributes.argtypes = [_uints, _uints, _size, _floats, _size, _size, _floats, _size, _floats, _size,
                                                ctypes.POINTER(ctypes.c_ubyte), _size, ctypes.c_float, ctypes.c_uint, _floats]
_lib.meshopt_simplifySloppy.argtypes = [_uints, _uints, _size, _floats, _size, _size, _size, ctypes.c_float, _floats]
for _f in (_lib.meshopt_simplify, _lib.meshopt_simplifyWithAttributes, _lib.meshopt_simplifySloppy):
    _f.restype = _size


def _in(a, kind):
    a = np.ascontiguousarray(a, dtype=kind)
    return a, a.ctypes.data_as(ctypes.POINTER(ctypes.c_float if kind == np.float32 else ctypes.c_ubyte if kind == np.uint8 else ctypes.c_uint))


def simplify(destination, indices, vertex_positions, target_index_count, target_error=0.01, options=0):
    i, pi = _in(indices, np.uint32)
    v, pv = _in(vertex_positions, np.float32)
    return _lib.meshopt_simplify(destination.ctypes.data_as(_uints), pi, len(i), pv, len(v), v.strides[0], target_index_count, target_error,
                                 options, None)


def simplify_with_attributes(destination, indices, vertex_positions, vertex_attributes, attribute_weights, target_index_count,
                             target_error=ctypes.c_float(0.01), vertex_lock=None, options=0):
    if not isinstance(target_error, ctypes.c_float):
        raise ctypes.ArgumentError("target_error: a ctypes.c_float is wanted (see above)")
    i, pi = _in(indices, np.uint32)
    v, pv = _in(vertex_positions, np.float32)
    a, pa = _in(vertex_attributes, np.float32)
    w, pw = _in(attribute_weights, np.float32)
    held, ph = (None, None) if vertex_lock is None else _in(vertex_lock, np.uint8)
    return _lib.meshopt_simplifyWithAttributes(destination.ctypes.data_as(_uints), pi, len(i), pv, len(v), v.strides[0], pa, a.strides[0], pw,
                                               len(w), ph, target_index_count, target_error, options, None)


def simplify_sloppy(destination, indices, vertex_positions, target_index_count, target_error=0.01):
    i, pi = _in(indices, np.uint32)
    v, pv = _in(vertex_positions, np.float32)
    return _lib.meshopt_simplifySloppy(destination.ctypes.data_as(_uints), pi, len(i), pv, len(v), v.strides[0], target_index_count,
                                       target_error, None)
