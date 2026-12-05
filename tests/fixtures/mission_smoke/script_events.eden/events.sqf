["TEST_sum", [2]] call OP_fnc_localEvent;
["TEST_sum", [3]] call OP_fnc_serverEvent;
["TEST_sum", [4]] call OP_fnc_globalEvent;
["TEST_sum", [5], 2] call OP_fnc_targetEvent;
EVT_done = 1;
