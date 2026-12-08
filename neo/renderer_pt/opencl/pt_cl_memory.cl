/*
========================
PT_FillBuffer

Apple's OpenCL buffer fill can report success without writing the buffer.
Keep initialization on the GPU and on the same in-order queue as its users.
========================
*/
__kernel void PT_FillBuffer( __global uchar *buffer, uchar value, ulong bytes ) {
	const size_t offset = get_global_id( 0 ) * 16;
	if ( offset >= bytes ) {
		return;
	}
	if ( bytes - offset >= 16 ) {
		vstore16( (uchar16)( value ), 0, buffer + offset );
	} else {
		for ( size_t i = offset; i < bytes; i++ ) {
			buffer[i] = value;
		}
	}
}
