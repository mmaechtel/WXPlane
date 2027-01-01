# Makes flight_sim.cpp's copy of harness.cpp, with the functions it replaces renamed: flight_prep.py harness.cpp out.cpp
import re,sys
s=open(sys.argv[1]).read()
for f in ("XPLMFindDataRef","XPLMGetDatavf","XPLMSetDatavf","XPLMSetDataf","XPLMGetDataf"):
    s,n=re.subn(r'(?m)^((?:XPLMDataRef|int|void|float) )'+f+r'\(', r'\1base_'+f+'(', s); assert n==1,(f,n)
s,n=re.subn(r'(?m)^CURLcode curl_easy_perform\(',r'CURLcode base_curl_easy_perform(',s); assert n==1
s,n=re.subn(r'(?m)^int main\(',r'int harness_main(',s); assert n==1
open(sys.argv[2],'w').write(s)
