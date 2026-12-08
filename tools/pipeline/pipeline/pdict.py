def make_int_dict() -> int:
    d = {1: 100, 2: 200, 3: 300}
    return d[2]    # 200

def dict_set_get() -> int:
    d = {}
    d[5] = 50
    d[7] = 70
    return d[5] + d[7]    # 120

def dict_count() -> int:
    d = {1: 10, 2: 20, 3: 30, 4: 40}
    return len(d)    # 4

def dict_overwrite() -> int:
    d = {1: 100}
    d[1] = 999
    return d[1]    # 999

def dict_str_keys() -> int:
    d = {"a": 1, "b": 2, "c": 3}
    return d["b"]    # 2

def dict_missing() -> int:
    d = {1: 100}
    return d[2]    # 0 (missing returns 0)
