#version 450
layout(push_constant) uniform Transform {vec4 row0;vec4 row1;vec4 row2;vec4 options;} t;
layout(location=0) in vec3 position;
layout(location=1) in vec4 color;
layout(location=0) out vec4 fragment_color;
layout(location=1) out float section_distance;
void main(){
    vec4 p=vec4(position,1);
    gl_Position=vec4(dot(t.row0,p),-dot(t.row1,p),dot(t.row2,p),1);
    fragment_color=vec4(color.rgb,color.a*t.options.x);
    section_distance=t.options.y==2?(position.z-t.options.z)/t.options.w:
                     t.options.y==3?(position.y-t.options.z)/t.options.w:0;
}
