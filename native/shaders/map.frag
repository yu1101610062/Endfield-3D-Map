#version 450
layout(location=0) in vec4 fragment_color;
layout(location=1) in float section_distance;
layout(location=0) out vec4 output_color;
void main(){if(abs(section_distance)>1)discard;output_color=vec4(fragment_color.rgb*fragment_color.a,fragment_color.a);}
